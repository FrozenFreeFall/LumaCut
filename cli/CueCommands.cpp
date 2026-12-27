#include "Cli.h"
#include "CueReview.h"
#include "PaperEdit.h"
#include <algorithm>
#include <utility>

namespace cli {
namespace {
using J=QJsonObject;
using A=QJsonArray;
void valid(bool pass,QString reason) {if (!pass) fail("INVALID_ARGUMENT",reason);}
int lane(const Context &ctx,const J &a,bool edit) {
    const auto track=trackIndex(ctx.p,a["track"].toString("T1"));
    valid(ctx.p.trackKind(track)==1,"请选择文字轨");
    if (edit && ctx.p.tracks[track].locked) fail("TRACK_LOCKED","文字轨已锁定");
    return track;
}
J proof(Context &ctx,const J &a) {
    using namespace CueReview;
    const bool replace=a["action"]=="subtitle.dictionary";
    const int t=lane(ctx,a,replace);
    const auto map=a["dictionary"].toObject();
    valid(!replace || !map.isEmpty(),"请提供词典 dictionary，例如 {\"易错字\":\"修正词\"}");
    QMap<QString,QString> terms;
    for (auto it=map.begin();it!=map.end();++it) {
        valid(it.value().isString(),"词典每一项必须是字符串");
        terms.insert(it.key(),it.value().toString());
    }
    Dictionary dict;
    QString error;
    if (!dict.load(terms,error)) fail("INVALID_ARGUMENT",error);
    if (ctx.dry && ctx.pendingRecognition && t==3) return {{"deferred",true}};
    const Checks settings{a["limit"].toInt(22),a["minMs"].toInt(500),a["maxCps"].toDouble(12)};
    auto report=CueReview::inspect(ctx.p,t,settings,dict,error);
    if (!error.isEmpty()) fail("INVALID_ARGUMENT",error);
    A issues;
    int changes=0;
    for (const auto &r:std::as_const(report)) {
        if (r.issues.isEmpty()) continue;
        auto &c=ctx.p.clips[r.index];
        if (replace && r.corrected==c.caption) continue;
        J item{{"id",c.id},{"start",c.startMs},{"text",c.caption},{"glyphs",r.glyphs},{"cps",r.cps},
               {"issues",A::fromStringList(r.issues)}};
        if (!r.breaks.isEmpty()) {
            A splits;
            for (auto point:r.breaks) splits.append(point);
            item["breaks"]=splits;
        }
        if (r.corrected!=c.caption) {
            item["corrected"]=r.corrected;
            ++changes;
            if (replace) setText(c,r.corrected);
        }
        issues.append(item);
    }
    return {{"checked",report.size()},{"count",issues.size()},{"issues",issues},{"dictionaryMatches",changes}};
}
J highlight(Context &ctx,const J &a) {
    const int t=lane(ctx,a,true);
    const bool on=a["enabled"].toBool(true);
    const bool timed=a.contains("glyphMs");
    const auto only=a["id"].toString();
    const auto terms=a["words"].toArray();
    valid(!a.contains("id") || !only.trimmed().isEmpty(),"id 不能为空");
    valid(!timed || (!only.isEmpty() && on),"传入 glyphMs 时须设 id 并启用高亮");
    valid(!a.contains("words") || (only.isEmpty() && !terms.isEmpty() && terms.size()<=512),
          "words 请提供 1 至 512 个关键词；不能与 id 一起使用");
    QStringList keywords;
    for (const auto &term:terms) {
        valid(!term.toString().trimmed().isEmpty(),"关键词不能为空");
        keywords<<term.toString();
    }
    if (ctx.dry && ctx.pendingRecognition && t==3) return {{"deferred",true}};
    A ids;
    int exact=0;
    for (const auto &r:ctx.p.subtitleRows(t)) {
        auto &c=ctx.p.clips[r.second];
        if (!PaperEdit::isCue(c) || (!only.isEmpty() && c.id!=only)) continue;
        if (!keywords.isEmpty() && std::none_of(keywords.cbegin(),keywords.cend(),[&](const QString &k){
                return c.caption.contains(k,Qt::CaseInsensitive);})) continue;
        if (timed) {
            const auto times=a["glyphMs"].toArray();
            valid(times.size()==PaperEdit::Transcript(c).glyphs.size(),"glyphMs 数量须和可见字数相同");
            qint64 last=-1;
            QVariantList values;
            for (const auto &v:times) {
                const auto ms=v.toInteger(-1);
                valid(ms>last && ms<c.duration(),"glyphMs 须为句内严格递增、非负且小于字幕时长的毫秒值");
                values<<ms;
                last=ms;
            }
            c.fx["glyphMs"]=values;
        }
        if (on && c.animation=="typewriter") c.animation.clear();
        c.highlight=on;
        if (PaperEdit::Transcript(c).timed) ++exact;
        ids.append(c.id);
    }
    if (!only.isEmpty() && ids.isEmpty()) fail("NOT_FOUND","未找到所选文字轨的字幕 "+only);
    return {{"ids",ids},{"count",ids.size()},{"timed",exact},{"enabled",on}};
}
J translate(Context &ctx,const J &a) {
    const auto from=lane(ctx,a,false);
    const auto to=trackIndex(ctx.p,a["target"].toString("T2"));
    valid(ctx.p.trackKind(to)==1 && from!=to,"请指定不同的原文和译文轨");
    if (ctx.p.tracks.at(to).locked) fail("TRACK_LOCKED","译文轨已锁定");
    valid(a.contains("file")!=a.contains("table"),"请指定本地 JSON 文件 file 或逐句对照表 table，两者二选一");
    auto table=a["table"].toObject();
    if (a.contains("file")) {
        const auto path=absolute(a["file"].toString());
        workspacePath(path);
        if (ctx.dry && ctx.planned(path)) return {{"deferred",true}};
        table=parseObject(readFile(ctx.input(path),16*1024*1024));
    }
    if (ctx.dry && ctx.pendingRecognition && (from==3 || to==3)) return {{"deferred",true}};
    QString error;
    const auto rows=CueReview::translate(ctx.p,from,to,table,error);
    if (!error.isEmpty()) fail("INVALID_ARGUMENT",error);
    A pairs,unmatched;
    int created=0;
    for (const auto &r:rows) {
        if (!r.reason.isEmpty()) unmatched.append(J{{"id",r.source},{"text",r.text},{"reason",r.reason}});
        else {
            pairs.append(J{{"id",r.source},{"targetId",r.target},{"created",r.created}});
            if (r.created) ++created;
        }
    }
    return {{"track",trackName(ctx.p,from)},{"target",trackName(ctx.p,to)},{"created",created},
            {"count",pairs.size()},{"pairs",pairs},{"unmatched",unmatched}};
}
J speakers(Context &ctx,const J &a) {
    const auto t=lane(ctx,a,false);
    QMap<int,QString> labels;
    const auto input=a["speakers"].toObject();
    for (auto it=input.begin();it!=input.end();++it) {
        const auto track=trackIndex(ctx.p,it.key());
        const auto name=it.value().toString().trimmed();
        valid(ctx.p.trackKind(track)==2 && !name.isEmpty() && name.size()<=128 &&
              !labels.contains(track) && !labels.values().contains(name),"请为每个独立录音轨指定唯一姓名");
        labels.insert(track,name);
    }
    valid(labels.size()>=2,"至少需要两条独立的说话人录音轨");
    if (ctx.dry && ctx.pendingRecognition && t==3) return {{"deferred",true}};
    QString error;
    const auto rows=CueReview::assign(ctx.p,t,labels,a["minDb"].toDouble(-42),a["marginDb"].toDouble(6),
        error,[&](int done){
            if (ctx.progress) ctx.progress(done,"对比分轨录音");
            return !ctx.cancelled || !ctx.cancelled();
        });
    if (ctx.cancelled && ctx.cancelled()) fail("CANCELLED","已取消");
    if (!error.isEmpty()) fail("AUDIO_ANALYSIS",error);
    A assignments;
    int unassigned=0;
    for (const auto &row:rows) {
        const auto &c=ctx.p.clips.at(row.index);
        J item{{"id",c.id},{"text",c.caption},{"start",c.startMs},{"levelDb",row.db},{"marginDb",row.marginDb}};
        if (row.track<0) {item["reason"]=row.reason;++unassigned;}
        else {item["track"]=trackName(ctx.p,row.track);item["speaker"]=row.speaker;}
        assignments.append(item);
    }
    return {{"assignments",assignments},{"count",rows.size()},{"unassigned",unassigned}};
}
}

void registerCueReview(Registry &r) {
    r.add("subtitle.proofread","检查文字轨（默认 T1）过快、过短、过长、相邻重复、重叠、字级时间以及自定义词典。默认 22 字、500 ms、12 字/秒。返回建议断句索引及修正文本。",
          {{"track","string"},{"limit","int[2,500]"},{"minMs","int[1,60000]"},{"maxCps","number[0.5,100]"},{"dictionary","object"}},proof,false);
    r.add("subtitle.dictionary","按 dictionary 对象的原词到新词映射批量修正。优先最长匹配，不级联替换。清除改动句的识别时间戳。",
          {{"track","string"},{"dictionary","object!"}},proof);
    r.add("subtitle.highlight","启用逐字高亮（替换打字机动画），enabled=false 关闭。按 id 或包含 words 关键词的整句筛选，默认整条文字轨。单句可传相对于句首的 glyphMs 毫秒数组。",
          {{"track","string"},{"id","string"},{"words","array"},{"glyphMs","array"},{"enabled","bool"}},highlight);
    r.add("subtitle.translate","按本地 JSON 表精确匹配整句，在独立译文轨同步添加字幕（默认 T1 → T2）。table 或 file 二选一，格式为原句到译文的对象。保留原文与已有译文，unmatched 返回缺失或位置冲突。无需模型，不在线翻译。",
          {{"track","string"},{"target","string"},{"table","object"},{"file","string"}},translate);
    r.add("subtitle.speakers","按独立录音轨在每句内的原始能量差，估计说话人。speakers 如 {\"A1\":\"主持人\",\"A2\":\"嘉宾\"}。低于 -42 dB 或差距小于 6 dB 时不给结论。不支持从同一混音中识别身份。",
          {{"track","string"},{"speakers","object!"},{"minDb","number[-90,-1]"},{"marginDb","number[0.1,40]"}},speakers,false);
}
}
