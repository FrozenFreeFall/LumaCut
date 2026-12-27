#include "Cli.h"
#include "AVTools.h"
#include "EditOps.h"
#include "PaperEdit.h"
#include <QSet>
#include <algorithm>

namespace cli {
namespace {
using namespace PaperEdit;
using J=QJsonObject;
using A=QJsonArray;
void require(bool valid,const QString &message) {if(!valid) fail("INVALID_ARGUMENT",message);}
int integer(const QJsonValue &value) {
    require(value.toInt(-1)>=0,"文字索引须为非负整数");
    return value.toInt();
}
J describe(const Cut &cut) {
    J row{{"start",cut.start},{"end",cut.end},{"reason",cut.reason}};
    if (!cut.id.isEmpty()) {
        row["id"]=cut.id;row["from"]=cut.from;row["to"]=cut.to;
        row["text"]=cut.text;row["estimated"]=cut.estimated;
    }
    return row;
}
A list(const Cuts &cuts) {
    A a;
    for (const auto &c:cuts) a.append(describe(c));
    return a;
}
J commit(Context &ctx,const Cuts &cuts) {
    QString error;
    const auto before=ctx.p.duration();
    if (!apply(ctx.p,cuts,error,ctx.cancelled)) {
        if (ctx.cancelled && ctx.cancelled()) fail("CANCELLED",error);
        fail("INVALID_PLAN",error);
    }
    const auto ranges=merge(cuts);
    return {{"beforeMs",before},{"afterMs",ctx.p.duration()},{"removedMs",total(ranges)},
            {"shortenedMs",before-ctx.p.duration()},{"ranges",list(cuts)},{"count",ranges.size()}};
}
J plan(Context &ctx,const J &a) {
    const auto items=a["ranges"].toArray();
    require(!items.isEmpty() && items.size()<=10000,"ranges 需要 1 至 10000 个原时间线区间");
    Cuts cuts;
    for (const auto &item:items) {
        auto o=item.toObject();
        Cut cut;
        cut.start=o.take("start").toInteger(-1);cut.end=o.take("end").toInteger(-1);
        cut.reason=o.take("reason").toString("range");
        o.remove("estimated");
        if (o.contains("id")) {
            cut.id=o.take("id").toString();
            require(!cut.id.trimmed().isEmpty(),"字幕 id 不能为空");
            cut.from=integer(o.take("from"));cut.to=integer(o.take("to"));
            cut.text=o.take("text").toString();
            require(!cut.text.isEmpty(),"请提供原始 text 以校验当前文稿");
        }
        require(o.isEmpty(),"ranges 含未知参数");
        cuts<<cut;
    }
    return commit(ctx,cuts);
}
QStringList wordsFor(const J &a) {
    if (!a.contains("words")) return defaultFillers();
    const auto words=a["words"].toArray();
    require(!words.isEmpty() && words.size()<=256,"words 需要 1 至 256 个口头禅");
    QStringList result;
    for (const auto &value:words) {
        const auto word=value.toString().trimmed();
        require(!word.isEmpty() && word.size()<=80,"口头禅须为 1 至 80 个字符");
        result<<word;
    }
    return result;
}

J transcript(Context &ctx,const J &a) {
    const auto &p=ctx.p;
    const auto alias=a["track"].toString("T1");
    const int track=trackIndex(p,alias);
    require(p.trackKind(track)==1,"请选择文字轨");
    const bool inspect=a["action"]=="media.transcript";
    if (!inspect && (p.tracks[track].locked || !p.tracks[track].ripple))
        fail("TRACK_LOCKED","请解锁字幕轨并开启该轨道的波纹跟随");
    if (ctx.dry && ctx.pendingRecognition && track==3) return {{"deferred",true}};
    const auto words=wordsFor(a);
    Cuts cuts;
    if (a["action"]=="edit.byTranscript") {
        require(a.contains("ids")!=a.contains("cuts"),"ids 和 cuts 二选一");
        const bool whole=a.contains("ids");
        const auto rows=a[whole?"ids":"cuts"].toArray();
        require(!rows.isEmpty() && rows.size()<=10000,"请提供 1 至 10000 条删减操作");
        for (const auto &v:rows) {
            auto o=whole?J{{"id",v}}:v.toObject();
            const auto id=o.take("id").toString();
            const auto &c=p.clips.at(clipIndex(p,id));
            require(c.track==track && isCue(c),"请指定目标轨道上的字幕 "+id);
            Transcript tx(c);
            if (o.contains("keep")) {
                const auto keep=o.take("keep");
                require(keep.isString() && tx.edits(c,keep.toString(),cuts),"keep 只能删减原文，改字请用 subtitle.update");
            } else {
                require(o.contains("from")==o.contains("to"),"from 与 to 需同时提供");
                const int first=o.contains("from")?integer(o.take("from")):0;
                const int last=o.contains("to")?integer(o.take("to")):int(c.caption.size());
                Cut cut;
                require(tx.select(c,first,last,cut),"选择范围必须包含完整字词");
                if (o.contains("text")) require(o.take("text")==cut.text,"text 与当前所选原文不一致");
                cuts<<cut;
            }
            require(o.isEmpty(),"cuts 含未知参数");
        }
        return commit(ctx,cuts);
    }
    const auto rows=p.subtitleRows(track);
    A cues;
    int count=0;
    for (const auto &r:rows) {
        const auto &c=p.clips.at(r.second);
        if (!isCue(c)) continue;
        ++count;
        if (a["action"]=="edit.removeFillers" && a["asrOnly"].toBool() && !c.fx.value("asr").toBool()) continue;
        cuts+=fillers(c,words);
        if (!inspect) continue;
        const Transcript tx(c);
        J cue{{"id",c.id},{"text",c.caption},{"start",c.startMs},{"end",c.startMs+c.duration()},
              {"timed",tx.timed},{"asr",c.fx.value("asr").toBool()}};
        if (a["glyphs"].toBool()) {
            A points;
            for (const auto &g:tx.glyphs)
                points.append(J{{"from",g.from},{"to",g.to},{"start",c.startMs+g.ms}});
            cue["glyphs"]=points;
        }
        cues.append(cue);
    }
    if (inspect) return {{"track",alias},{"cues",cues},{"ranges",list(cuts)},{"count",count},
                          {"estimatedRemovalMs",total(merge(cuts))}};
    require(count>0,"请先在所选轨道导入或识别字幕");
    return commit(ctx,cuts);
}

AVAnalysis::Envelope analyze(Context &ctx,int index,bool sample=false) {
    QString error;
    AVAnalysis::Envelope envelope;
    const bool ok=AVAnalysis::readEnvelope(ctx.p.clips.at(index),envelope,error,sample,[&](int percent){
        if (ctx.progress) ctx.progress(percent,"分析声音");
        return !ctx.cancelled || !ctx.cancelled();
    });
    if (!ok && ctx.cancelled && ctx.cancelled()) fail("CANCELLED","已取消音频分析");
    if (!ok) fail("AUDIO_ANALYSIS",error);
    return envelope;
}

J silence(Context &ctx,const J &a) {
    const auto i=clipIndex(ctx.p,a["id"].toString());
    const auto &c=ctx.p.clips.at(i);
    const auto &track=ctx.p.tracks.at(c.track);
    const bool edit=a["action"]=="edit.removeSilence";
    if (edit && (track.locked || (c.track && !track.ripple))) fail("TRACK_LOCKED","所选音视频轨道已锁定或不参与波纹剪辑");
    const auto ms=a["minMs"].toInt(500),pad=a["paddingMs"].toInt(100);
    require(ms>2*pad,"持续时间需大于两端留白之和");
    const auto base=ctx.p.startOf(i);
    Cuts cuts;
    const auto data=analyze(ctx,i);
    for (auto r:data.pauses(a["thresholdDb"].toDouble(-38),ms,pad))
        cuts.append({base+r.first,base+qMin(r.second,c.duration()),{},{},"silence"});
    if (edit) {
        if (total(cuts)>=c.duration()-2*pad-10 && !cuts.isEmpty())
            fail("NO_SPEECH","整段低于阈值，请调整参数或检查音流，已保留原片");
        return commit(ctx,cuts);
    }
    return {{"ranges",list(cuts)},{"count",cuts.size()},{"estimatedRemovalMs",total(cuts)}};
}

J syncAudio(Context &ctx,const J &a) {
    auto &p=ctx.p;
    const auto ref=clipIndex(p,a["reference"].toString()),target=clipIndex(p,a["target"].toString());
    auto &clip=p.clips[target];
    require(ref!=target && clip.track!=0,"目标必须是另一条非主轨音视频片段");
    if (p.tracks[clip.track].locked) fail("TRACK_LOCKED","目标轨道已锁定");
    const auto x=analyze(ctx,ref,true),y=analyze(ctx,target,true);
    double score=0;
    const auto lag=x.offset(y,score);
    if (score<a["confidence"].toDouble(.4)) fail("MATCH_FAILED","音频波形相似度不足");
    const auto start=p.startOf(ref)+lag;
    require(start>=0 && start<=315360000000LL,"对齐后目标超出时间线");
    const auto previous=clip.startMs;
    clip.startMs=start;
    return {{"id",clip.id},{"beforeMs",previous},{"start",start},{"offsetMs",lag},{"confidence",score}};
}

J beats(Context &ctx,const J &a) {
    auto &p=ctx.p;
    require(a.contains("id")!=a.contains("beats"),"请选择音频片段 id 或传入时间线 beats 数组");
    QVector<qint64> times;
    if (a.contains("id")) {
        const int i=clipIndex(p,a["id"].toString());
        const auto base=p.startOf(i);
        for (auto t:analyze(ctx,i).onsets()) times<<base+t;
    } else {
        for (const auto &value:a["beats"].toArray()) {
            const auto ms=value.toInteger(-1);
            require(ms>=0 && ms<=315360000000LL && (times.isEmpty() || ms>times.last()),"beats 必须是严格升序的时间线毫秒整数");
            times<<ms;
        }
    }
    A points;
    for (auto t:std::as_const(times)) points.append(t);
    if (a["action"]=="media.beats") return {{"beats",points},{"count",points.size()}};
    if (p.tracks[0].locked) fail("TRACK_LOCKED","主轨已锁定");
    const auto min=a["minMs"].toInt(250);
    const auto sources=a["media"].toArray();
    if (a.contains("media")) require(!sources.isEmpty(),"media 不能为空");
    if (p.mainDuration()==0 && sources.isEmpty()) fail("NO_VIDEO","空主轨请指定 media 数组");
    A ids,used;
    qint64 last=sources.isEmpty()?0:p.mainDuration();
    const auto end=p.mainDuration();
    for (auto time:std::as_const(times)) {
        if (ctx.cancelled && ctx.cancelled()) fail("CANCELLED","已取消");
        if (time-last<min) continue;
        if (sources.isEmpty()) {
            if (time>=end) break;
            const auto index=p.indexAt(time);
            if (index<0 || time-p.startOf(index)<min || p.startOf(index)+p.clips[index].duration()-time<min) continue;
            if (!p.split(time,index)) continue;
            ids.append(p.clips.at(index+1).id);
        } else {
            const auto &m=p.library.at(mediaIndex(ctx,sources.at(ids.size()).toString()));
            require(m.kind!=MediaKind::Audio,"卡点画面请选择视频、图片或 GIF");
            Clip c;
            c.id=newClipId(p);c.media=m;c.outMs=time-last;
            require(c.outMs<=604800000 && (c.isImage() || c.outMs<=m.durationMs) && c.outMs>=p.minimumSourceMs(c),
                    "素材时长不符合相邻卡点间隔");
            p.clips<<c;
            ids.append(c.id);
        }
        used.append(time);
        last=time;
        if (!sources.isEmpty() && ids.size()==sources.size()) break;
    }
    require(!ids.isEmpty() && (sources.isEmpty() || ids.size()==sources.size()),"可用节拍不足，请调整 minMs、节拍位置或素材数量");
    return {{"ids",ids},{"times",used},{"count",used.size()},{"durationMs",p.duration()}};
}
}
void registerPaperEdit(Registry &r) {
    const Fields silenceArgs{{"id","string!"},{"thresholdDb","number[-90,-6]"},{"minMs","int[60,60000]"},{"paddingMs","int[0,10000]"}};
    r.add("media.silence","分析时间线片段，返回可供 edit.applyPlan 使用的区间。默认 -38 dBFS、500 ms，保留两侧各 100 ms。",silenceArgs,silence,false);
    r.add("media.beats","提取片段中能量突增的时间线位置，单位毫秒。",{{"id","string!"}},beats,false);
    r.add("media.transcript","按时间列出 T1 或指定文字轨文稿，glyphs=true 返回可见字的时间和 UTF-16 索引，timed=false 表示估算。words 指定按标点或空格分隔的口头禅。返回候选 ranges。",
          {{"track","string"},{"words","array"},{"glyphs","bool"}},transcript,false);
    r.add("edit.applyPlan","按原始时间线 ranges 数组跨轨波纹删除，元素含 start 和 end，单位毫秒，重叠合并。可直接使用文稿候选区间。",
          {{"ranges","array!"}},plan);
    r.add("edit.removeSilence","压缩所选片段的静音区间，主轨和参与波纹的未锁轨道同步剪辑。先用 media.silence 检查候选。",silenceArgs,silence);
    r.add("edit.removeFillers","删除单独成词的口头禅及其后标点。默认 T1，可自定义 words 数组，asrOnly=true 只处理识别字幕。",
          {{"track","string"},{"words","array"},{"asrOnly","bool"}},transcript);
    r.add("edit.byTranscript","按字幕删减音视频。默认 T1。整句传 ids 数组，局部传 cuts 数组，每项含 id 及 from/to（UTF-16 左闭右开，text 可核对原文）或 keep 保留原文子序列。",{{"track","string"},{"ids","array"},{"cuts","array"}},transcript);
    r.add("edit.syncAudio","波形匹配 reference 和 target 片段，移动副轨 target。前 120 秒，偏移 ±30 秒，confidence 阈值默认 0.4。",
          {{"reference","string!"},{"target","string!"},{"confidence","number[0.1,1]"}},syncAudio);
    r.add("edit.byBeats","按 id 检测的节拍或 beats 毫秒数组切分 V1。传 media 素材 ID 数组时按节拍间隔追加镜头。minMs 默认为 250。",
          {{"id","string"},{"beats","array"},{"media","array"},{"minMs","int[40,60000]"}},beats);
}
} // namespace cli
