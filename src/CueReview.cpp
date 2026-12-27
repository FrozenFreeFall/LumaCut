#include "CueReview.h"
#include "AVTools.h"
#include "PaperEdit.h"
#include "SubtitleTools.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace CueReview {
bool Dictionary::load(const QMap<QString,QString> &rules,QString &error) {
    error.clear();
    entries.clear();
    if (rules.size()>4096) {error="词典最多 4096 条。";return false;}
    for (auto it=rules.cbegin();it!=rules.cend();++it) {
        if (it.key().trimmed().isEmpty() || it.key().size()>128 || it.value().size()>256 ||
            it.key().contains(QChar::Null) || it.value().contains(QChar::Null)) {
            error="词典原词须为 1 至 128 个字符，替换词最多 256 个字符。";return false;
        }
        entries[it.key().front()].append({it.key(),it.value()});
    }
    for (auto &group:entries)
        std::sort(group.begin(),group.end(),[](const auto &a,const auto &b){return a.first.size()>b.first.size();});
    return true;
}
bool Dictionary::replace(const QString &text,QString &out,QString &error) const {
    // Single pass, longest match first. A replacement must never be consumed
    // again by a later dictionary entry in the same request.
    out.clear();
    for (int i=0;i<text.size();) {
        const auto it=entries.constFind(text.at(i));
        int consumed=0;
        if (it!=entries.cend()) for (const auto &rule:it.value()) {
            if (!QStringView(text).mid(i).startsWith(rule.first)) continue;
            out+=rule.second;
            consumed=int(rule.first.size());
            break;
        }
        if (consumed) i+=consumed;
        else out+=text.at(i++);
        if (out.size()>16384) {error="替换结果超过单条字幕长度上限。";return false;}
    }
    if (out.trimmed().isEmpty()) {error="替换将清空整条字幕。";return false;}
    return true;
}
void setText(Clip &c,const QString &text) {
    if (c.caption==text) return;
    c.caption=text;
    c.fx.remove("asr");
    c.fx.remove("glyphMs");
}
QVector<Report> inspect(const Project &p,int track,const Checks &checks,const Dictionary &dict,QString &error) {
    error.clear();
    QVector<Report> result;
    qint64 end=0;
    QString last;
    for (const auto &row:p.subtitleRows(track)) {
        const auto &c=p.clips.at(row.second);
        if (!PaperEdit::isCue(c)) continue;
        const auto size=int(PaperEdit::Transcript(c).glyphs.size());
        Report r{row.second,{},c.caption,{},size,1000.*size/c.duration()};
        if (!dict.entries.isEmpty() && !dict.replace(c.caption,r.corrected,error)) {
            error=c.id+" "+error;return {};
        }
        if (r.corrected!=c.caption) r.issues<<"dictionary";
        if (row.first<end) r.issues<<"overlap";
        if (c.duration()<checks.minimum) r.issues<<"short";
        if (r.cps>checks.maxCps) r.issues<<"fast";
        if (size>checks.limit) {
            r.issues<<"long";r.breaks=captionBreaks(c.caption,checks.limit);
        }
        if (last==c.caption.simplified()) r.issues<<"duplicate";
        if (c.fx.contains("glyphMs") && !PaperEdit::Transcript(c).timed) r.issues<<"invalidTiming";
        if (c.caption.trimmed()!=c.caption) r.issues<<"whitespace";
        last=c.caption.simplified();
        end=qMax(end,row.first+c.duration());
        result<<r;
    }
    return result;
}

QVector<Assignment> assign(const Project &p,int track,const QMap<int,QString> &labels,
                           double minimumDb,double marginDb,QString &error,
                           const std::function<bool(int)> &advance) {
    error.clear();
    QVector<Assignment> results;
    for (const auto &row:p.subtitleRows(track))
        if (PaperEdit::isCue(p.clips.at(row.second))) results.append({row.second,-1,{},{}});
    if (results.isEmpty()) {error="没有可分组的字幕。";return {};}
    if (labels.size()<2) {error="请至少选择两条独立的说话人录音轨。";return {};}
    QMap<int,QVector<double>> energies;
    int total=0,done=0;
    for (const auto &c:p.clips) if (labels.contains(c.track) && c.media.hasAudio && !c.freeze) ++total;
    for (const auto &c:p.clips) {
        if (!labels.contains(c.track) || !c.media.hasAudio || c.freeze) continue;
        AVAnalysis::Envelope data;
        if (!AVAnalysis::readEnvelope(c,data,error,false,[&](int v){return !advance || advance((100*done+v)/total);})) {
            if (error.isEmpty()) error="分析已取消。";
            return {};
        }
        ++done;
        auto &values=energies[c.track];
        if (values.isEmpty()) values.resize(results.size());
        // Prefix energy lets us compare the raw microphones over the exact
        // same window, including uncovered silence before/after a recording.
        QVector<double> prefix(data.rms.size()+1);
        for (int i=0;i<data.rms.size();++i) prefix[i+1]=prefix.at(i)+data.rms.at(i)*data.rms.at(i);
        for (int i=0;i<results.size();++i) {
            const auto &cue=p.clips.at(results.at(i).index);
            if (cue.startMs>=c.startMs+c.duration()) break;
            if (cue.startMs+cue.duration()<=c.startMs) continue;
            const auto start=qBound<qint64>(0,(cue.startMs-c.startMs)/10,data.rms.size());
            const auto end=qBound<qint64>(start,(cue.startMs+cue.duration()-c.startMs+9)/10,data.rms.size());
            values[i]+=(prefix.at(end)-prefix.at(start))*10/cue.duration();
        }
    }
    if (energies.size()!=labels.size()) {error="所选录音轨中有轨道不存在可分析的声音。";return {};}
    for (int i=0;i<results.size();++i) {
        auto &a=results[i];
        double runnerUp=-120;
        for (auto it=energies.cbegin();it!=energies.cend();++it) {
            const double db=10*std::log10(qMax(1.e-12,it.value().at(i)));
            if (db>a.db) {runnerUp=a.db;a.db=db;a.track=it.key();}
            else if (db>runnerUp) runnerUp=db;
        }
        a.marginDb=a.db-runnerUp;
        if (a.db<minimumDb) a.reason="quiet";
        else if (a.marginDb<marginDb) a.reason="ambiguous";
        else a.speaker=labels.value(a.track);
        if (!a.reason.isEmpty()) a.track=-1;
    }
    return results;
}
}

QVector<CueReview::Translation> CueReview::translate(Project &p,int from,int to,const QJsonObject &table,QString &error) {
    error.clear();
    if (p.trackKind(from)!=1 || p.trackKind(to)!=1 || from==to || p.tracks.at(to).locked) {
        error="请指定不同的文字轨，并解锁译文轨。";return {};
    }
    if (table.isEmpty() || table.size()>50000) {error="翻译表需要 1 到 50000 组原文和译文。";return {};}
    QHash<QString,QString> phrases;
    for (auto it=table.begin();it!=table.end();++it) {
        const auto original=it.key().trimmed(),translated=it.value().toString().trimmed();
        if (original.isEmpty() || translated.isEmpty() || original.size()>16384 || translated.size()>16384 ||
            phrases.contains(original) || translated.contains(QChar::Null)) {
            error="翻译表应为 JSON 对象，键为唯一原句，值为非空译文，单句最多 16384 个字符。";return {};
        }
        phrases.insert(original,translated);
    }
    // Existing target captions belong to the user. Reuse exact matches and
    // report timeline conflicts instead of overwriting an unrelated line.
    const auto target=p.subtitleRows(to);
    QHash<qint64,QVector<int>> byStart;
    QVector<qint64> ends;
    for (const auto &row:target) {
        byStart[row.first]<<row.second;
        ends<<qMax(ends.isEmpty()?qint64(0):ends.last(),row.first+p.clips.at(row.second).duration());
    }
    QVector<Translation> result;
    QVector<Clip> additions;
    for (const auto &row:p.subtitleRows(from)) {
        const auto &c=p.clips.at(row.second);
        if (!PaperEdit::isCue(c)) continue;
        Translation r{c.id,c.caption,{},{},false};
        const auto text=phrases.value(c.caption.trimmed());
        if (text.isEmpty()) r.reason="missing";
        else {
            for (int index:byStart.value(c.startMs)) {
                const auto &other=p.clips.at(index);
                if (other.duration()==c.duration() && other.caption==text) {r.target=other.id;break;}
            }
            const auto until=c.startMs+c.duration();
            const auto before=std::lower_bound(target.cbegin(),target.cend(),until,
                [](const auto &v,qint64 end){return v.first<end;})-target.cbegin();
            if (r.target.isEmpty() && before>0 && ends.at(before-1)>c.startMs) r.reason="occupied";
            if (r.target.isEmpty() && r.reason.isEmpty()) {
                Clip translated;
                translated.media={"",604800000,0,0,false,MediaKind::Text};
                translated.track=to;translated.startMs=c.startMs;translated.outMs=c.duration();
                translated.caption=text;translated.font=c.font;
                translated.y=.24;translated.fontSize=40;translated.textColor="#ffda89";
                r.target=translated.id;r.created=true;
                additions<<translated;
            }
        }
        result<<r;
    }
    if (result.isEmpty()) {error="原文轨没有字幕。";return {};}
    p.clips+=additions;
    return result;
}
