#include "PaperEdit.h"
#include "EditOps.h"

#include <QHash>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <utility>

namespace PaperEdit {
bool isCue(const Clip &c) {
    return c.isText() && !c.caption.trimmed().isEmpty() && !c.fx.contains("shape")
        && !c.fx.value("adjustment").toBool() && !c.fx.value("title").toBool();
}

Transcript::Transcript(const Clip &cue) {
    // ASR timestamps correspond to visible graphemes, not UTF-16 code units.
    const auto &text=cue.caption;
    QTextBoundaryFinder split(QTextBoundaryFinder::Grapheme,text);
    int a=0;
    for (int b=int(split.toNextBoundary());b>=0;b=int(split.toNextBoundary())) {
        if (!QStringView(text).mid(a,b-a).trimmed().isEmpty()) glyphs.append({a,b,0});
        a=b;
    }
    const auto times=cue.fx.value("glyphMs").toList();
    timed=!glyphs.isEmpty() && glyphs.size()==times.size();
    qint64 last=-1;
    for (int i=0;timed && i<glyphs.size();++i) {
        bool valid=false;
        auto ms=times.at(i).toLongLong(&valid);
        if (!valid || ms<=last || ms>=cue.duration()) {timed=false;break;}
        glyphs[i].ms=last=ms;
    }
    if (!timed) for (int i=0;i<glyphs.size();++i)
        glyphs[i].ms=cue.duration()*i/glyphs.size();
}

bool Transcript::select(const Clip &cue,int from,int to,Cut &cut,QString reason) const {
    if (from<0 || to<=from || to>cue.caption.size()) return false;
    auto it=std::lower_bound(glyphs.cbegin(),glyphs.cend(),from,
        [](const Glyph &g,int i){return g.to<=i;});
    if (it==glyphs.cend() || it->from>=to || it->from<from) return false;
    auto end=std::lower_bound(it,glyphs.cend(),to,[](const Glyph &g,int i){return g.from<i;});
    if ((end-1)->to>to) return false;
    cut.id=cue.id;cut.from=from;cut.to=to;cut.reason=reason;
    cut.text=cue.caption.mid(from,to-from);
    cut.start=cue.startMs+(from==0?0:it->ms);
    cut.end=cue.startMs+(end==glyphs.cend()?cue.duration():end->ms);
    cut.estimated=!timed && (from || to!=cue.caption.size());
    return cut.end>cut.start;
}

// A paper edit can only remove words. Rewording a subtitle must not invent speech.
bool Transcript::edits(const Clip &cue,const QString &keep,Cuts &out) const {
    const auto &s=cue.caption;
    int first=0,at=0;
    for (int i=0;i<s.size();++i) {
        if (at==keep.size() || s.at(i)!=keep.at(at)) continue;
        if (i>first) {
            Cut cut;
            if (!select(cue,first,i,cut)) return false;
            out<<cut;
        }
        ++at;
        first=i+1;
    }
    if (at!=keep.size()) return false;
    if (first<s.size()) {
        Cut cut;
        if (!select(cue,first,int(s.size()),cut)) return false;
        out<<cut;
    }
    return true;
}

QStringList defaultFillers() { return {"嗯","呃","额","那个","然后"}; }

Cuts fillers(const Clip &c,const QStringList &words) {
    const auto text=c.caption;
    // Match whole spoken segments. "那个" in "那个小岛" is not a filler.
    const auto boundary=[](QChar ch){return ch.isSpace() || ch.isPunct();};
    Transcript tx(c);
    Cuts result;
    for (int i=0;i<text.size();) {
        if (boundary(text[i])) {++i;continue;}
        const int first=i;
        while (i<text.size() && !boundary(text[i])) ++i;
        auto word=text.mid(first,i-first);
        if (!words.contains(word,Qt::CaseInsensitive)) continue;
        while (i<text.size() && boundary(text[i])) ++i;
        Cut cut;
        if (tx.select(c,first,i,cut,"filler")) result<<cut;
    }
    return result;
}

Cuts merge(Cuts cuts) {
    std::sort(cuts.begin(),cuts.end(),[](const Cut &a,const Cut &b) {return a.start<b.start;});
    Cuts spans;
    for (const auto &cut:std::as_const(cuts)) {
        if (spans.isEmpty() || spans.last().end<cut.start) spans.append({cut.start,cut.end});
        else spans.last().end=qMax(spans.last().end,cut.end);
    }
    return spans;
}

qint64 total(const Cuts &ranges) {
    qint64 result=0;
    for (const auto &cut:ranges) result+=cut.end-cut.start;
    return result;
}

namespace {
// Positions inside a removed interval collapse to its left boundary.
struct Shift {
    Cuts spans;
    QVector<qint64> prefix{0};
    explicit Shift(const Cuts &cuts):spans(merge(cuts)) {
        for (const auto &r:std::as_const(spans)) prefix<<prefix.last()+(r.end-r.start);
    }
    qint64 operator()(qint64 t) const {
        const auto it=std::lower_bound(spans.cbegin(),spans.cend(),t,
            [](const Cut &r,qint64 ms){return r.end<=ms;});
        return (it==spans.cend()?t:qMin(it->start,t))-prefix[it-spans.cbegin()];
    }
};

bool adjustCaption(Clip &c,const Cuts &selected,const Shift &shift) {
    const auto start=c.startMs,stop=start+c.duration();
    const auto nextStart=shift(start),nextLength=shift(stop)-nextStart;
    if (nextLength<=0) return false;
    c.startMs=nextStart;
    if (nextLength==stop-start) return true;
    c.inMs=0;c.outMs=nextLength;c.speed=1;
    QVector<Keyframe> keys;
    for (auto k:std::as_const(c.keys)) {
        k.ms=shift(qMin(stop,start+k.ms))-nextStart;
        if (!keys.isEmpty() && keys.last().ms==k.ms) keys.last()=k;
        else keys<<k;
    }
    c.keys=keys;
    // Keep one text object per original cue. Splitting it like a video clip
    // would repeat its entire line on both sides of each deleted word.
    if (selected.isEmpty()) {
        const auto times=c.fx.value("glyphMs").toList();
        if (!times.isEmpty()) {
            QVariantList updated;
            for (const auto &time:times)
                updated<<qBound<qint64>(0,shift(start+qBound<qint64>(0,time.toLongLong(),stop-start))-nextStart,nextLength-1);
            c.fx["glyphMs"]=updated;
        }
        return true;
    }
    const auto times=c.fx.value("glyphMs").toList();
    QVariantList updated;
    QVector<bool> drop(c.caption.size(),false);
    for (const auto &cut:selected) for (int i=cut.from;i<cut.to;++i) drop[i]=true;
    QTextBoundaryFinder glyphs(QTextBoundaryFinder::Grapheme,c.caption);
    int first=0,n=0;
    QString text;
    for(int end=int(glyphs.toNextBoundary());end>=0;end=int(glyphs.toNextBoundary())) {
        const auto glyph=c.caption.mid(first,end-first);
        const bool visible=!glyph.trimmed().isEmpty();
        if (!drop.at(first)) {
            text+=glyph;
            if(visible && n<times.size()) {
                const auto ms=qBound<qint64>(0,times.at(n).toLongLong(),stop-start);
                updated<<qBound<qint64>(0,shift(start+ms)-nextStart,nextLength-1);
            }
        }
        if (visible) ++n;
        first=end;
    }
    c.caption=text.trimmed();
    c.fx.remove("asr");
    if (n==times.size() && !updated.isEmpty()) c.fx["glyphMs"]=updated;
    else c.fx.remove("glyphMs");
    return !c.caption.isEmpty();
}
}

bool apply(Project &p,const Cuts &cuts,QString &error,const std::function<bool()> &cancelled) {
    error.clear();
    if (cuts.isEmpty()) return true;
    const auto reject=[&](const QString &why){error=why;return false;};
    if (cuts.size()>10000) return reject("一次最多处理 10000 个区间");
    const auto duration=p.duration();
    const bool main=p.mainDuration()>0;
    if (main && p.tracks[0].locked) return reject("主轨已锁定，请先解锁");
    QHash<QString,int> byId;
    for (int i=0;i<p.clips.size();++i) byId.insert(p.clips.at(i).id,i);
    QSet<int> av;
    for (int i=0;i<p.tracks.size();++i) {
        const auto &t=p.tracks.at(i);
        if (p.trackKind(i)!=1 && !t.locked && (!i || t.ripple)) av.insert(i);
    }
    QHash<QString,Cuts> selected;
    for (const auto &cut:cuts) {
        if (cut.start<0 || cut.end<=cut.start || cut.end>duration) return reject("删减区间超出原时间线");
        if (cut.id.isEmpty()) continue;
        const auto i=byId.value(cut.id,-1);
        if (i<0) return reject("找不到字幕 "+cut.id);
        const auto &c=p.clips.at(i);
        const auto &track=p.tracks.at(c.track);
        if (track.locked || !track.ripple) return reject("目标字幕轨已锁定或已关闭波纹跟随");
        Cut actual;
        if (!isCue(c) || !Transcript(c).select(c,cut.from,cut.to,actual)
            || actual.text!=cut.text || actual.start!=cut.start || actual.end!=cut.end)
            return reject("字幕或时间已改变，请重新生成剪辑方案");
        selected[c.id]<<cut;
    }
    Shift shift(cuts);
    auto next=p;
    if (!av.isEmpty()) for (auto it=shift.spans.crbegin();it!=shift.spans.crend();++it) {
        if (cancelled && cancelled()) return reject("已取消");
        EditOps::eraseRange(next,it->start,it->end,av);
    }
    // Derive marks from the original map even if a cut only covers a
    // subtitle gap beyond the end of V1 and eraseRange found no AV clip.
    next.markers.clear();
    for (auto ms:p.markers) if (shift(ms+1)>shift(ms)) next.markers<<shift(ms);
    next.rangeIn=shift(p.rangeIn);next.rangeOut=shift(p.rangeOut);
    if (next.rangeIn==next.rangeOut) next.rangeIn=next.rangeOut=0;
    if (main && qAbs(next.mainDuration()-shift(p.mainDuration()))>1) {
        return reject("剪辑点会留下不足一帧的主轨片段，请将切点移到片段边界");
    }
    QVector<Clip> result;
    result.reserve(next.clips.size());
    for (auto c:std::as_const(next.clips)) {
        const auto &lane=next.tracks.at(c.track);
        if (c.isText() && !lane.locked && lane.ripple && !adjustCaption(c,selected.value(c.id),shift)) continue;
        result<<c;
    }
    next.clips=std::move(result);
    if (cancelled && cancelled()) return reject("已取消");
    p=std::move(next);
    return true;
}
} // namespace PaperEdit
