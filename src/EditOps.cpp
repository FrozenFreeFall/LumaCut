#include "EditOps.h"
#include <QHash>
#include <QUuid>
#include <algorithm>

namespace EditOps {
QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

QVector<qint64> starts(const Project &p)
{
    QVector<qint64> result;
    result.reserve(p.clips.size());
    qint64 cursor = 0;
    for (const auto &c : p.clips) {
        result << (c.track ? c.startMs : cursor);
        if (!c.track) cursor += c.duration();
    }
    return result;
}

int findClip(const Project &p, const QString &id)
{
    for (int i=0; i<p.clips.size(); ++i) if (p.clips[i].id==id) return i;
    return -1;
}

QSet<int> related(const Project &p, QSet<int> selection)
{
    if (selection.isEmpty() || selection.size()==p.clips.size()) return selection;
    auto memberships = [](const Clip &c, auto fn) {
        if (!c.groupId.isEmpty()) fn("g"+c.groupId);
        if (!c.linkId.isEmpty()) fn("l"+c.linkId);
        if (!c.compoundId.isEmpty()) fn("c"+c.compoundId.section('/',0,0));
    };
    QVector<int> pending;
    for (int i : std::as_const(selection)) {
        const auto &c=p.clips.at(i);
        if (!c.groupId.isEmpty() || !c.linkId.isEmpty() || !c.compoundId.isEmpty()) pending << i;
    }
    if (pending.isEmpty()) return selection;
    QHash<QString,QVector<int>> members;
    for (int i=0;i<p.clips.size();++i)
        memberships(p.clips[i],[&](const QString &key){ members[key] << i; });
    while (!pending.isEmpty()) {
        memberships(p.clips[pending.takeLast()],[&](const QString &key) {
            for (int other : members.take(key)) {
                if (selection.contains(other)) continue;
                selection.insert(other);
                pending << other;
            }
        });
    }
    return selection;
}

QSet<int> followers(const Project &p)
{
    QSet<int> result;
    if (p.ripple)
        for (int i=1;i<p.tracks.size();++i)
            if (!p.tracks[i].locked && p.tracks[i].ripple) result.insert(i);
    return result;
}

namespace {
// Trim in source time so a cut through a reversed, retimed or animated clip
// uses the same key interpolation and frame rules as the inspector.
bool slice(const Clip &source, qint64 from, qint64 until, int fps, Clip &result)
{
    if (until<=from) return false;
    result=source;
    const qint64 span=source.outMs-source.inMs;
    const auto offset = [&](qint64 t) {
        return t>=source.duration() ? span : qBound<qint64>(0,qRound64(t*source.speed),span);
    };
    const auto a=offset(from), b=offset(until);
    if (b<=a) return false;
    if (a || b!=span) {
        Project part;
        part.fps=fps;
        result.track=0;
        part.clips.append(result);
        if (!part.trim(0,source.reverse ? source.outMs-b : source.inMs+a,
                       source.reverse ? source.outMs-a : source.inMs+b)) return false;
        result=part.clips.first();
        result.track=source.track;
    }
    if (from) {
        result.transition.clear();
        result.fadeInMs=0;
    }
    if (until<source.duration()) result.fadeOutMs=0;
    return true;
}

void timeMarks(Project &p, qint64 pos, qint64 delta)
{
    auto shifted=[=](qint64 t){ return t<pos ? t : qMax(pos,t+delta); };
    if (delta<0)
        p.markers.removeIf([=](qint64 t){ return t>=pos && t<pos-delta; });
    for (auto &m:p.markers) m=shifted(m);
    if (p.rangeIn || p.rangeOut) {
        p.rangeIn=shifted(p.rangeIn);
        if (p.rangeOut) p.rangeOut=shifted(p.rangeOut);
        if (p.rangeIn>=p.rangeOut && p.rangeOut) p.rangeIn=p.rangeOut=0;
    }
}

bool erase(Project &p, qint64 begin, qint64 end, const QSet<int> &tracks, bool close)
{
    begin=qMax<qint64>(0,begin);
    if (end<=begin) return false;
    const qint64 delta=close ? end-begin : 0;
    QVector<Clip> output;
    output.reserve(p.clips.size());
    qint64 cursor=0;
    bool changed=false;
    for (const auto &clip:std::as_const(p.clips)) {
        const auto start=clip.track ? clip.startMs : cursor;
        const auto stop=start+clip.duration();
        if (!clip.track) cursor=stop;
        if (p.tracks.at(clip.track).locked || (!tracks.isEmpty() && !tracks.contains(clip.track)) ||
            stop<=begin || (start>=end && (!clip.track || !delta))) {
            output << clip;
            continue;
        }
        changed=true;
        if (start>=end) {
            output << clip;
            output.last().startMs-=delta;
            continue;
        }
        Clip piece;
        const bool left=start<begin && slice(clip,0,begin-start,p.fps,piece);
        if (left) output << piece;
        if (stop>end && slice(clip,end-start,clip.duration(),p.fps,piece)) {
            if (left) piece.id=newId();
            if (piece.track) piece.startMs=end-delta;
            output << piece;
        }
    }
    if (!changed) return false;
    p.clips=std::move(output);
    if (close && !p.tracks[0].locked && (tracks.isEmpty() || tracks.contains(0)))
        timeMarks(p,begin,-delta);
    return true;
}

int anchor(Project &p,qint64 ms)
{
    if (ms>=p.mainDuration()) return int(p.clips.size());
    int at=p.indexAt(ms);
    if (at>=0 && ms>p.startOf(at)) {
        if (p.split(ms,at)) ++at;
        else if (ms-p.startOf(at)>p.clips.at(at).duration()/2) ++at;
    }
    return at<0 ? int(p.clips.size()) : at;
}
}

// Clipboard offsets are measured against the first selected timeline time.
// A ripple cut removes the intersecting portions of follower clips as well,
// so those portions must travel with the user-selected V1 material.
QVector<Clip> extract(const Project &p,const QVector<int> &ids,qint64 *end)
{
    const auto times=starts(p);
    const auto lanes=followers(p);
    const QSet<int> explicitIds(ids.cbegin(),ids.cend());
    qint64 first=p.duration(), last=0;
    QVector<QPair<qint64,qint64>> ranges;
    for (int i:ids) {
        const auto stop=times[i]+p.clips[i].duration();
        first=qMin(first,times[i]);
        last=qMax(last,stop);
        if (p.clips[i].track) continue;
        if (!ranges.isEmpty() && ranges.last().second==times[i]) ranges.last().second=stop;
        else ranges.append({times[i],stop});
    }
    QVector<Clip> result;
    for (int i:ids) {
        result << p.clips[i];
        result.last().startMs=times[i]-first;
    }
    for (int i=0;!ranges.isEmpty() && !lanes.isEmpty() && i<p.clips.size();++i) {
        const auto &c=p.clips[i];
        if (!lanes.contains(c.track) || explicitIds.contains(i)) continue;
        auto r=std::lower_bound(ranges.cbegin(),ranges.cend(),times[i],
            [](const auto &range,qint64 t){return range.second<=t;});
        const auto stop=times[i]+c.duration();
        for (;r!=ranges.cend() && r->first<stop;++r) {
            Clip piece;
            const auto from=qMax(times[i],r->first),until=qMin(stop,r->second);
            if (!slice(c,from-times[i],until-times[i],p.fps,piece)) continue;
            piece.startMs=from-first;
            result << piece;
        }
    }
    // V1 is magnetic. Skipped V1 intervals disappear on paste, so move
    // the overlays of later selected ranges by exactly the same amount.
    if (ranges.size()>1) {
        QVector<qint64> skipped{0};
        for (int j=1;j<ranges.size();++j)
            skipped << skipped.last()+ranges[j].first-ranges[j-1].second;
        for (auto &c:result) {
            if (!c.track) continue;
            const auto pos=c.startMs+first;
            const auto r=std::upper_bound(ranges.cbegin(),ranges.cend(),pos,
                [](qint64 t,const auto &range){return t<range.first;});
            const int j=int(r-ranges.cbegin())-1;
            if (j>=0) c.startMs-=skipped[j];
        }
    }
    if (end) *end=last;
    return result;
}

bool eraseRange(Project &p, qint64 begin, qint64 end,const QSet<int> &tracks)
{
    return erase(p,begin,end,tracks,true);
}

void insertTime(Project &p, qint64 pos, qint64 length, const QSet<int> &tracks)
{
    if (length<=0 || tracks.isEmpty()) return;
    QVector<Clip> out;
    out.reserve(p.clips.size());
    for (const auto &c:std::as_const(p.clips)) {
        if (!c.track || !tracks.contains(c.track) || p.tracks[c.track].locked || c.startMs+c.duration()<=pos) {
            out << c;
            continue;
        }
        if (c.startMs>=pos) {
            out << c;
            out.last().startMs+=length;
            continue;
        }
        Clip left,right;
        if (slice(c,0,pos-c.startMs,p.fps,left) && slice(c,pos-c.startMs,c.duration(),p.fps,right)) {
            right.id=newId();
            right.startMs=pos+length;
            out << left << right;
        } else out << c;
    }
    p.clips=std::move(out);
    if (tracks.contains(0)) timeMarks(p,pos,length);
}

int followTrim(const Project &before, Project &after, int index,bool leadingStill)
{
    const auto &source=before.clips[index];
    if (!before.ripple || source.track) return index;
    const auto trimmed=after.clips.at(index);
    const auto from=before.startOf(index);
    const auto oldEnd=from+source.duration();
    const auto lanes=followers(before);
    auto ripple=[&](qint64 at,qint64 removed) {
        if (!removed) return;
        if (!lanes.isEmpty()) {
            if (removed>0) eraseRange(after,at,at+removed,lanes);
            else insertTime(after,at,-removed,lanes);
        }
        timeMarks(after,at,-removed);
    };
    const auto change=source.duration()-trimmed.duration();
    const auto front=leadingStill && (source.freeze || source.isImage()) ? change :
        qRound64((source.reverse ? source.outMs-trimmed.outMs : trimmed.inMs-source.inMs)/source.speed);
    const auto back=change-front;
    // Apply the right edge first so the source coordinates of the left
    // edge remain valid even when both endpoints change in one action.
    ripple(oldEnd-qMax<qint64>(0,back),back);
    ripple(from,front);
    return findClip(after,source.id);
}

namespace {
template<class Map>
void remapMarks(Project &p, Map map, bool retimed)
{
    for (auto &m:p.markers) m=map(m);
    std::sort(p.markers.begin(),p.markers.end());
    p.markers.erase(std::unique(p.markers.begin(),p.markers.end()),p.markers.end());
    // A change of speed preserves the order of I/O. A reorder may not.
    if (!retimed) return;
    p.rangeIn=map(p.rangeIn);
    if (p.rangeOut) {
        p.rangeOut=map(p.rangeOut);
        if (p.rangeIn>=p.rangeOut) p.rangeIn=p.rangeOut=0;
    }
}
}

// During a move or speed change, follow the original V1 clip under each
// secondary clip's start. User-moved clips already have their final times.
void remapFollowers(const Project &before, Project &after, const QSet<int> &moved)
{
    if (!before.ripple) return;
    const auto lanes=followers(before);
    const auto old=starts(before), now=starts(after);
    QHash<QString,int> index;
    QVector<qint64> mainStarts;
    QVector<int> main;
    for (int i=0;i<after.clips.size();++i) index.insert(after.clips.at(i).id,i);
    for (int i=0;i<before.clips.size();++i)
        if (!before.clips[i].track) { mainStarts << old[i]; main << i; }
    if (main.isEmpty()) return;
    const auto oldEnd=before.mainDuration(), newEnd=after.mainDuration();
    auto map=[&](qint64 t) {
        if (t>=oldEnd) return t+newEnd-oldEnd;
        int m=std::upper_bound(mainStarts.cbegin(),mainStarts.cend(),t)-mainStarts.cbegin()-1;
        if (m<0) return t;
        const auto &original=before.clips[main[m]];
        const int to=index.value(original.id,-1);
        if (to<0 || after.clips.at(to).track) return t;
        const auto &current=after.clips.at(to);
        const auto offset=qRound64((t-mainStarts[m])*original.speed/current.speed);
        return now[to]+qMin(current.duration()-1,offset);
    };
    for (int i=0;i<before.clips.size();++i) {
        const auto &c=before.clips[i];
        if (moved.contains(i) || !lanes.contains(c.track)) continue;
        const int to=index.value(c.id,-1);
        if (to>=0 && after.clips.at(to).track==c.track) after.clips[to].startMs=map(c.startMs);
    }
    remapMarks(after,map,moved.isEmpty());
}

// A speed curve replaces one clip with contiguous pieces in playback order.
// Walk source durations so rounding each piece at the original speed cannot
// accumulate drift, even when the original clip plays backwards.
void remapSpeedCurve(const Project &before, Project &after, int index)
{
    if (!before.ripple || index<0 || index>=before.clips.size()) return;
    const auto &old=before.clips.at(index);
    if (old.track) return;
    const int last=index+int(after.clips.size()-before.clips.size());
    const auto start=before.startOf(index), end=start+old.duration();
    const auto delta=after.mainDuration()-before.mainDuration();
    auto map=[&](qint64 t) {
        if (t<start) return t;
        if (t>=end) return t+delta;
        double offset=(t-start)*old.speed;
        qint64 at=start;
        for (int i=index;i<=last;++i) {
            const auto &part=after.clips.at(i);
            const auto span=part.outMs-part.inMs;
            if (offset<span) return at+qMin(part.duration()-1,qRound64(offset/part.speed));
            offset-=span;
            at+=part.duration();
        }
        return at;
    };
    const auto lanes=followers(before);
    for (auto &c:after.clips)
        if (lanes.contains(c.track)) c.startMs=map(c.startMs);
    remapMarks(after,map,true);
}

int paste(Project &p, QVector<Clip> clips, qint64 base)
{
    if (clips.isEmpty()) return -1;
    qint64 duration=0, firstMain=-1;
    for (const auto &clip:std::as_const(clips)) {
        if (clip.track<0 || clip.track>=p.tracks.size() || p.tracks[clip.track].locked) return -1;
        if (clip.track) continue;
        if (firstMain<0) firstMain=clip.startMs;
        duration+=clip.duration();
    }
    int at=int(p.clips.size());
    if (duration) {
        at=anchor(p,base+firstMain);
        // Non-main clips may be interleaved in storage. Calculate the
        // magnetic insertion time by counting only preceding V1 clips.
        qint64 actual=0;
        for (int i=0;i<at;++i) if (!p.clips.at(i).track) actual+=p.clips.at(i).duration();
        if (actual<firstMain) return -1;
        base=actual-firstMain;
        if (p.ripple) {
            auto lanes=followers(p);
            lanes.insert(0);
            const auto before=at<p.clips.size() ? p.clips.at(at).id : QString{};
            insertTime(p,actual,duration,lanes);
            at=before.isEmpty() ? int(p.clips.size()) : findClip(p,before);
            if (at<0) return -1;
        }
    }
    QHash<QString,QString> copies;
    auto remap=[&](QString &id) {
        if (id.isEmpty()) return;
        auto parts=id.split('/');
        for (auto &part:parts) {
            if (!copies.contains(part)) copies.insert(part,newId());
            part=copies.value(part);
        }
        id=parts.join('/');
    };
    int first=at;
    for (auto &c:clips) {
        c.id=newId();
        remap(c.linkId); remap(c.groupId); remap(c.compoundId);
        if (c.track) c.startMs+=base;
        else c.startMs=0;
        p.clips.insert(at++,c);
    }
    return first;
}

int place(Project &p, Clip c,qint64 ms,bool overwrite)
{
    const bool audio=c.media.kind==MediaKind::Audio;
    if (c.track<0) c.track=audio ? 7 : 0;
    if (c.track>=p.tracks.size() || p.tracks[c.track].locked) return -1;
    const int kind=p.trackKind(c.track);
    if (kind==1 || (audio && kind!=2) || (kind==2 && !c.media.hasAudio)) return -1;
    c.audioLane=kind==2;
    if (c.track) {
        if (ms<0) {
            ms=0;
            for (const auto &other:std::as_const(p.clips))
                if (other.track==c.track) ms=qMax(ms,other.startMs+other.duration());
        }
        c.startMs=ms;
        if (!kind) { c.scale=.38; c.x=.26; c.y=-.24; }
        if (overwrite) erase(p,ms,ms+c.duration(),{c.track},false);
        p.clips.append(c);
        return int(p.clips.size())-1;
    }
    if (ms<0) ms=p.mainDuration();
    ms=qMin(ms,p.mainDuration());
    if (overwrite) erase(p,ms,ms+c.duration(),{0},false);
    else if (p.ripple) {
        auto lanes=followers(p); lanes.insert(0);
        insertTime(p,ms,c.duration(),lanes);
    }
    const int at=anchor(p,ms);
    p.clips.insert(at,c);
    return at;
}
}
