#include "Cli.h"
#include "EditOps.h"

#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <cmath>

namespace cli {
namespace {
using Object = QJsonObject;
using Array = QJsonArray;

void writable(const Project &p,int lane) {
    if (p.tracks.at(lane).locked)
        fail("TRACK_LOCKED","请先解锁轨道 "+trackName(p,lane));
}

Object summary(const Project &p,int i) {
    const auto &c=p.clips.at(i);
    return {{"clipId",c.id},{"track",trackName(p,c.track)},{"startMs",p.startOf(i)},
            {"durationMs",c.duration()},{"in",c.inMs},{"out",c.outMs},{"speed",c.speed},{"reverse",c.reverse}};
}

QVector<int> indices(const Project &p,const Array &ids) {
    QVector<int> result;
    QHash<QString,int> byId;
    for (int i=0;i<p.clips.size();++i) byId.insert(p.clips.at(i).id,i);
    for (const auto &v:ids) {
        if (!v.isString() || v.toString().isEmpty()) fail("INVALID_ARGUMENT","ids 必须是片段 ID 字符串数组");
        const int i=byId.value(v.toString(),-1);
        byId.remove(v.toString());
        if (i<0) fail("INVALID_ARGUMENT","找不到片段或 ID 重复 "+v.toString());
        result.append(i);
    }
    if (result.isEmpty()) fail("INVALID_ARGUMENT","ids 不可为空");
    return result;
}

QVector<int> selection(const Project &p,int index,bool related) {
    if (!related) return {index};
    auto items=EditOps::related(p,{index}).values();
    std::sort(items.begin(),items.end());
    return items;
}

Object trackCommand(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const auto op=a["action"].toString();
    int lane=-1;
    if (op=="track.add") {
        int kind=QStringList{"video","text","audio"}.indexOf(a["kind"].toString());
        lane=p.addTrack(kind,a["name"].toString("新轨道"));
        if (lane<0) fail("TRACK_LIMIT","轨道名称不能为空，且最多支持 64 轨");
        if (!a.contains("name")) p.tracks[lane].name=trackName(p,lane);
    } else {
        lane=trackIndex(p,a["track"].toString());
    }
    if (op=="track.remove") {
        writable(p,lane);
        if (!p.removeTrack(lane)) fail("TRACK_NOT_EMPTY","只能删除已清空的自建轨道");
        return {{"removed",a["track"]},{"trackCount",int(p.tracks.size())}};
    }
    if (op=="track.reorder") {
        const int other=trackIndex(p,a["with"].toString());
        writable(p,lane);
        writable(p,other);
        if ((p.trackKind(lane)==2)!=(p.trackKind(other)==2)) fail("TRACK_TYPE","音频轨只能与其他音频轨交换顺序");
        std::swap(p.tracks[lane].order,p.tracks[other].order);
    } else {
        auto &t=p.tracks[lane];
        if (t.locked && a["locked"].toBool(true)) writable(p,lane);
        if (a.contains("name")) {
            t.name=a["name"].toString().trimmed();
            if (t.name.isEmpty() || t.name.size()>80) fail("INVALID_ARGUMENT","轨道名称需要 1 至 80 个字符");
        }
        t.locked=a["locked"].toBool(t.locked);
        t.hidden=a["hidden"].toBool(t.hidden);
        t.muted=a["muted"].toBool(t.muted);
        t.ripple=a["ripple"].toBool(t.ripple);
        t.height=a["height"].toInt(t.height);
        for (const auto *field:{"gain","pan","solo"}) {
            if (!a.contains(field)) continue;
            const auto value=a[field];
            const auto neutral=QString(field)=="gain"?1.:0.;
            if ((value.isBool() && !value.toBool()) || (value.isDouble() && value.toDouble()==neutral)) t.fx.remove(field);
            else t.fx[field]=value.toVariant();
        }
    }
    const auto &t=p.tracks.at(lane);
    return {{"track",trackName(p,lane)},{"name",t.name},{"locked",t.locked},{"hidden",t.hidden},
            {"muted",t.muted},{"ripple",t.ripple},{"order",t.order},{"height",t.height},
            {"gain",t.fx.value("gain",1).toDouble()},{"pan",t.fx.value("pan",0).toDouble()},
            {"solo",t.fx.value("solo").toBool()}};
}

Object timeline(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const auto op=a["action"].toString();
    if (op=="timeline.ripple") {
        p.ripple=a["enabled"].toBool();
        return {{"ripple",p.ripple}};
    }
    if (op=="timeline.marker") {
        const auto mode=a["mode"].toString("add");
        const auto at=a["time"].toInteger(-1);
        if (mode=="clear") p.markers.clear();
        else if (at<0 || (mode=="add" && at>p.duration())) fail("INVALID_RANGE","请指定时间线内的标记位置 time");
        else if (mode=="remove") p.markers.removeAll(at);
        else if (!p.markers.contains(at)) p.markers.append(at);
        std::sort(p.markers.begin(),p.markers.end());
        Array marks;
        for (auto t:p.markers) marks.append(t);
        return {{"markers",marks}};
    }
    if (op=="timeline.range") {
        p.rangeIn=a["in"].toInteger();
        p.rangeOut=a["out"].toInteger();
        p.loop=a["loop"].toBool(false);
        if ((p.rangeIn || p.rangeOut || p.loop) && (p.rangeOut<=p.rangeIn || p.rangeOut>p.duration()))
            fail("INVALID_RANGE","区间需要 0 ≤ in < out ≤ 工程时长，传两个 0 清除区间");
        return {{"in",p.rangeIn},{"out",p.rangeOut},{"loop",p.loop}};
    }
    if (op=="timeline.erase") {
        const auto from=a["start"].toInteger(p.rangeIn),to=a["end"].toInteger(p.rangeOut);
        if (from>=to || to>p.duration()) fail("INVALID_RANGE","请指定有效的删除区间");
        QSet<int> lanes;
        for (int lane=0;lane<p.tracks.size();++lane)
            if (!p.tracks[lane].locked && (!lane || p.tracks[lane].ripple)) lanes.insert(lane);
        if (lanes.isEmpty() || !EditOps::eraseRange(p,from,to,lanes))
            fail("NO_TARGET","没有可执行波纹删除的片段");
        p.rangeIn=p.rangeOut=0;
        p.loop=false;
        return {{"durationMs",p.duration()},{"removedMs",to-from}};
    }
    const auto lane=trackIndex(p,a["track"].toString());
    writable(p,lane);
    if (lane==0) fail("TRACK_TYPE","主轨始终自动合拢");
    QVector<int> order;
    for (int i=0;i<p.clips.size();++i) if (p.clips.at(i).track==lane) order<<i;
    std::stable_sort(order.begin(),order.end(),[&](int x,int y){ return p.clips.at(x).startMs<p.clips.at(y).startMs; });
    qint64 end=0,shift=0;
    int gaps=0;
    for (int i:order) {
        auto &c=p.clips[i];
        if (c.startMs>end) { shift+=c.startMs-end; ++gaps; }
        end=qMax(end,c.startMs+c.duration());
        c.startMs-=shift;
    }
    return {{"gaps",gaps},{"removedMs",shift}};
}

// Split back to front, so the indices of the remaining cuts stay valid.
Object split(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const bool all=a["action"].toString()=="timeline.split";
    const int selected=all ? -1 : clipIndex(p,a["id"].toString());
    const auto at=a["time"].toInteger();
    const auto times=EditOps::starts(p);
    QString link,requested;
    if (!all) {
        const auto &c=p.clips.at(selected);
        if (at<=times[selected] || at>=times[selected]+c.duration()) fail("INVALID_RANGE","time 应位于所选片段内部");
        link=c.linkId;
        requested=newClipId(p,a["newId"].toString());
    }
    QHash<QString,QString> links;
    Array cuts;
    for (int i=int(p.clips.size())-1;i>=0;--i) {
        const auto c=p.clips.at(i);
        if (all) {
            if (p.tracks.at(c.track).locked) continue;
        } else {
            if (i!=selected && (link.isEmpty() || c.linkId!=link)) continue;
            writable(p,c.track);
        }
        if (times[i]>=at || times[i]+c.duration()<=at) continue;
        if (!p.split(at,i)) fail("INVALID_RANGE","切点两侧各须至少保留一帧");
        auto &right=p.clips[i+1];
        if (i==selected) right.id=requested;
        if (!c.linkId.isEmpty()) {
            if (!links.contains(c.linkId)) links.insert(c.linkId,EditOps::newId());
            right.linkId=links.value(c.linkId);
        }
        cuts.prepend(Object{{"left",c.id},{"right",right.id}});
    }
    if (cuts.isEmpty()) fail("NO_TARGET","没有可分割的片段");
    if (!links.isEmpty()) {
        // Linked clips beginning after the cut follow the right half.
        const auto starts=EditOps::starts(p);
        for (int i=0;i<p.clips.size();++i) {
            auto &c=p.clips[i];
            if (starts[i]>=at && !p.tracks.at(c.track).locked && links.contains(c.linkId)) c.linkId=links.value(c.linkId);
        }
    }
    Object result{{"cuts",cuts}};
    if (!all) result["clipId"]=requested;
    return result;
}

Object addClip(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    Clip clip;
    clip.media=p.library.at(mediaIndex(ctx,a["media"].toString()));
    clip.id=newClipId(p,a["id"].toString());
    clip.track=trackIndex(p,a["track"].toString(clip.media.kind==MediaKind::Audio?"A3":"V1"));
    writable(p,clip.track);
    clip.inMs=a["in"].toInteger();
    clip.outMs=a["out"].toInteger(clip.media.durationMs);
    if (clip.outMs-clip.inMs<p.minimumSourceMs(clip) || (!clip.isImage() && clip.outMs>clip.media.durationMs))
        fail("INVALID_RANGE","原片选段长度不足一帧或超出素材时长");
    const qint64 start=a["start"].toInteger(-1);
    const auto mode=a["mode"].toString(start<0 ? "append" : "place");
    if ((mode=="append")!=(start<0)) fail("INVALID_ARGUMENT","追加时省略 start，指定位置时需提供 start");
    if (clip.track && mode=="insert") EditOps::insertTime(p,start,clip.duration(),{clip.track});
    const int i=EditOps::place(p,clip,start,mode=="overwrite");
    if (i<0) fail("TRACK_TYPE","目标轨道不接受该素材，请检查类型及音流");
    return summary(p,i);
}

Object concatenate(Context &ctx,const Object &a) {
    const auto sources=a["media"].toArray();
    if (sources.isEmpty()) fail("INVALID_ARGUMENT","media 应为非空素材 ID 数组");
    Array ids;
    for (const auto &v:sources) {
        if (!v.isString()) fail("INVALID_ARGUMENT","media 数组仅接受素材 ID");
        const auto &m=ctx.p.library.at(mediaIndex(ctx,v.toString()));
        const auto from=a["trimStart"].toInteger(),to=m.durationMs-a["trimEnd"].toInteger();
        const auto clip=addClip(ctx,{{"media",v},{"track","V1"},{"in",from},{"out",to}});
        ids.append(clip["clipId"]);
    }
    return {{"clipIds",ids},{"durationMs",ctx.p.duration()}};
}

Object reorder(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    writable(p,0);
    const auto items=indices(p,a["ids"].toArray());
    const Project old=p;
    QSet<int> moved;
    int count=0;
    for (int i=0;i<p.clips.size();++i) {
        if (p.clips.at(i).track) continue;
        if (count>=items.size() || old.clips[items[count]].track) fail("INVALID_ARGUMENT","请列出主轨所有片段 ID");
        const int index=items[count++];
        p.clips[i]=old.clips[index];
        moved.insert(index);
    }
    if (count!=items.size()) fail("INVALID_ARGUMENT","ids 只能包含主轨片段 ID");
    EditOps::remapFollowers(old,p,moved);
    return {{"clipIds",a["ids"]}};
}

Object bundle(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const auto op=a["action"].toString().section('.',1);
    const bool join=!op.startsWith("un");
    const bool compound=op=="compound" || op=="unpack";
    const bool link=op.endsWith("link");
    auto member=[&](Clip &c)->QString&{return compound?c.compoundId:link?c.linkId:c.groupId;};
    QVector<int> items;
    QString tag;
    if (join) {
        items=indices(p,a["ids"].toArray());
        if (items.size()<2) fail("INVALID_ARGUMENT","请至少提供两个不同的片段 ID");
        const auto expanded=EditOps::related(p,QSet<int>(items.cbegin(),items.cend()));
        items=expanded.values();
        std::sort(items.begin(),items.end());
        tag=EditOps::newId();
        if (compound) {
            const auto times=EditOps::starts(p);
            qint64 first=-1,stop=0,earliest=p.duration();
            for (int i:items) {
                const auto &c=p.clips.at(i);
                if (c.compoundId.count('/')>=7) fail("LIMIT","复合片段最多嵌套八层");
                earliest=qMin(earliest,times[i]);
                if (c.track) continue;
                if (first<0) first=times[i];
                else if (times[i]!=stop) fail("INVALID_RANGE","复合片段中的主轨镜头必须连续");
                stop=times[i]+c.duration();
            }
            if (first>=0 && earliest<first) fail("INVALID_RANGE","复合片段中的其他轨道不能早于主轨镜头");
        }
    } else {
        const int index=clipIndex(p,a["id"].toString());
        tag=member(p.clips[index]).section('/',0,0);
        if (tag.isEmpty()) fail("NO_TARGET","片段不属于指定的组");
        for (int i=0;i<p.clips.size();++i)
            if (member(p.clips[i]).section('/',0,0)==tag) items.append(i);
    }
    Array ids;
    for (int i:items) {
        auto &c=p.clips[i];
        writable(p,c.track);
        ids.append(c.id);
        auto &field=member(c);
        if (join) field=compound && !field.isEmpty() ? tag+"/"+field : tag;
        else field=compound ? field.section('/',1) : QString{};
    }
    return {{"bundleId",tag},{"clipIds",ids}};
}

Object removeClips(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const int index=clipIndex(p,a["id"].toString());
    const auto items=selection(p,index,a["related"].toBool(true));
    const auto times=EditOps::starts(p);
    QVector<QPair<qint64,qint64>> spans;
    Array deleted;
    for (auto it=items.crbegin();it!=items.crend();++it) {
        const int i=*it;
        const auto &c=p.clips.at(i);
        writable(p,c.track);
        deleted.append(c.id);
        if (c.track || !p.ripple) p.clips.removeAt(i);
        else if (!spans.isEmpty() && spans.last().first==times[i]+c.duration()) spans.last().first=times[i];
        else spans.append({times[i],times[i]+c.duration()});
    }
    auto lanes=EditOps::followers(p);
    lanes.insert(0);
    for (const auto &range:spans) EditOps::eraseRange(p,range.first,range.second,lanes);
    return {{"clipIds",deleted},{"durationMs",p.duration()}};
}

Object copyClips(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const int index=clipIndex(p,a["id"].toString());
    const auto items=selection(p,index,a["related"].toBool(true));
    qint64 end=0;
    auto copies=EditOps::extract(p,items,&end);
    const int selected=int(items.indexOf(index));
    if (a.contains("track")) {
        if (copies.size()!=1) fail("INVALID_ARGUMENT","成组复制时请保留原轨道");
        const auto lane=trackIndex(p,a["track"].toString());
        if (p.trackKind(lane)!=p.trackKind(copies[0].track)) fail("TRACK_TYPE","只能复制到同类轨道");
        copies[0].track=lane;
    }
    for (const auto &c:copies) writable(p,c.track);
    const auto id=newClipId(p,a["newId"].toString());
    const int first=EditOps::paste(p,copies,a["start"].toInteger(end));
    if (first<0) fail("INVALID_RANGE","无法保持所选片段在主轨的相对位置");
    p.clips[first+selected].id=id;
    auto result=summary(p,first+selected);
    Array all;
    for (int j=0;j<copies.size();++j) all.append(p.clips.at(first+j).id);
    result["clipIds"]=all;
    return result;
}

Object moveClips(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const int index=clipIndex(p,a["id"].toString());
    const auto items=selection(p,index,a["related"].toBool(true));
    const auto times=EditOps::starts(p);
    const auto old=p;
    const int target=a.contains("track")?trackIndex(p,a["track"].toString()):old.clips[index].track;
    if (p.trackKind(target)!=p.trackKind(old.clips[index].track)) fail("TRACK_TYPE","只能移动到同类轨道");
    if (items.size()>1 && target!=old.clips[index].track) fail("INVALID_ARGUMENT","成组移动时请保留轨道，或设置 related=false 单独移动");
    writable(p,target);
    qint64 delta=a["start"].toInteger(times[index])-times[index];
    const QSet<int> moved(items.cbegin(),items.cend());
    int first=-1;
    qint64 stop=0;
    for (int i:items) {
        const auto &c=old.clips[i];
        writable(p,c.track);
        if (i==index ? target : c.track) continue;
        if (first<0) first=i;
        else if (stop!=times[i]) fail("INVALID_RANGE","成组移动的主轨镜头应连续");
        stop=times[i]+c.duration();
    }
    if (first>=0) {
        // V1 is magnetic. Snap to a cut in the remaining sequence and
        // shift every selected overlay by the same time delta.
        const auto desired=times[first]+delta;
        qint64 cut=0;
        int insert=int(old.clips.size());
        for (int i=0;i<old.clips.size();++i) {
            const auto &c=old.clips[i];
            if (c.track || moved.contains(i)) continue;
            if (desired<cut+(c.duration()+1)/2) {insert=i;break;}
            cut+=c.duration();
        }
        delta=cut-times[first];
        p.clips.clear();
        for (int i=0;i<=old.clips.size();++i) {
            if (i==insert) {
                for (int j:items) {
                    Clip c=old.clips.at(j);
                    if (j==index) c.track=target;
                    c.startMs=c.track ? times[j]+delta : 0;
                    if (c.startMs<0 || c.startMs>315360000000LL) fail("INVALID_RANGE","成组移动超出可编辑时间范围");
                    p.clips.append(c);
                }
            }
            if (i<old.clips.size() && !moved.contains(i)) p.clips.append(old.clips.at(i));
        }
    } else {
        for (int i:items) {
            auto &c=p.clips[i];
            if (i==index) c.track=target;
            c.startMs=times[i]+delta;
            if (c.startMs<0 || c.startMs>315360000000LL) fail("INVALID_RANGE","片段移动超出可编辑时间范围");
        }
    }
    if (first>=0 || old.clips[index].track==0) EditOps::remapFollowers(old,p,moved);
    return summary(p,clipIndex(p,a["id"].toString()));
}

Object detach(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const int index=clipIndex(p,a["id"].toString());
    const auto source=p.clips.at(index);
    writable(p,source.track);
    if (!source.media.hasAudio || source.freeze || source.isAudio()) fail("NO_AUDIO","请指定带原声的视频片段");
    const auto start=p.startOf(index);
    const bool all=a["all"].toBool();
    const int count=all?qMax(1,source.media.audioStreams):1;
    if (all && a.contains("track")) fail("INVALID_ARGUMENT","分离所有音流时自动创建轨道，请省略 track");
    if (all && p.tracks.size()+count>Project::maxTracks) fail("TRACK_LIMIT","没有足够空间分离所有音流");
    const auto link=source.linkId.isEmpty()?EditOps::newId():source.linkId;
    p.clips[index].linkId=link;
    p.clips[index].volume=0;
    for (auto &k:p.clips[index].keys) k.volume=0;
    Array ids;
    for (int i=0;i<count;++i) {
        Clip c;
        c.track=all?p.addTrack(2,QString("音流 %1").arg(i+1)):trackIndex(p,a["track"].toString("A1"));
        if (p.trackKind(c.track)!=2) fail("TRACK_TYPE","请选择音频轨");
        writable(p,c.track);
        c.id=newClipId(p,i>0 ? QString{}:a["newId"].toString());
        c.audioLane=true;
        c.media=source.media;
        c.inMs=source.inMs; c.outMs=source.outMs; c.startMs=start;
        c.linkId=link; c.compoundId=source.compoundId;
        c.speed=source.speed; c.reverse=source.reverse; c.keys=source.keys; c.volume=source.volume;
        c.fadeInMs=source.fadeInMs; c.fadeOutMs=source.fadeOutMs;
        c.duck=source.duck; c.denoise=source.denoise; c.normalize=source.normalize;
        for (const auto *field:{"audioStream","bass","middle","treble","compressor","limiter","voiceFx","pitch","pan"})
            if (source.fx.contains(field)) c.fx[field]=source.fx.value(field);
        if (all) c.fx["audioStream"]=i;
        p.clips.append(c);
        ids.append(c.id);
    }
    return {{"clipId",ids.at(0)},{"clipIds",ids},{"linkId",link}};
}

Object freeze(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const int index=clipIndex(p,a["id"].toString());
    Clip c=p.clips.at(index);
    if (c.track || c.isImage() || c.freeze) fail("TRACK_TYPE","定格仅适用于主轨视频");
    writable(p,0);
    const auto at=a["time"].toInteger(),offset=at-p.startOf(index);
    if (offset<0 || offset>=c.duration()) fail("INVALID_RANGE","定格位置应在所选片段内");
    const auto state=c.at(offset);
    const auto frame=qRound64(offset*c.speed);
    c.inMs=qBound(c.inMs,c.reverse?c.outMs-1-frame:c.inMs+frame,c.outMs-1);
    c.outMs=c.inMs+a["duration"].toInteger(2000);
    if (c.outMs>604800000) fail("INVALID_RANGE","定格帧超出可用时间范围");
    c.x=state.x; c.y=state.y; c.scale=state.scale; c.rotation=state.rotation; c.opacity=state.opacity;
    c.id=newClipId(p,a["newId"].toString());
    c.keys.clear(); c.reverse=false; c.speed=1; c.volume=0; c.freeze=true;
    c.transition.clear(); c.linkId.clear();
    if (offset && !p.split(at,index)) fail("INVALID_RANGE","定格位置靠近切点不足一帧");
    p.clips.insert(index+int(offset>0),c);
    if (p.ripple) {
        auto lanes=EditOps::followers(p);
        lanes.insert(0);
        EditOps::insertTime(p,at,c.duration(),lanes);
    }
    return summary(p,clipIndex(p,c.id));
}

Object curve(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const int index=clipIndex(p,a["id"].toString());
    const Project before=p;
    const auto &old=before.clips[index];
    writable(p,old.track);
    const auto length=old.outMs-old.inMs;
    const int count=qMin(24,int(length/qMax<qint64>(100,p.minimumSourceMs(old))));
    if (old.isImage() || old.isText() || old.freeze || length<300 || count<2)
        fail("INVALID_RANGE","请选择不少于 300 毫秒且至少两帧的音视频片段");
    const double rates[]={a["begin"].toDouble(),a["middle"].toDouble(),a["end"].toDouble()};
    auto at=before.startOf(index);
    Project source;
    source.tracks=p.tracks;
    source.fps=p.fps;
    source.clips={old};
    p.clips.removeAt(index);
    Array ids;
    for (int i=0;i<count;++i) {
        auto part=source;
        const int j=old.reverse?count-1-i:i;
        if (!part.trim(0,old.inMs+length*j/count,old.inMs+length*(j+1)/count))
            fail("INVALID_RANGE","变速曲线中的片段不足一帧");
        Clip c=part.clips.at(0);
        const double t=2.*i/(count-1);
        const int k=t<1.?0:1;
        const double f=.5-.5*std::cos((t-k)*3.141592653589793);
        c.setSpeed(qBound(.25,rates[k]*(1.-f)+rates[k+1]*f,4.));
        if (i) { c.id=EditOps::newId(); c.fadeInMs=0; c.transition.clear(); }
        if (i+1<count) c.fadeOutMs=0;
        if (c.track) c.startMs=at;
        at+=c.duration();
        ids.append(c.id);
        p.clips.insert(index+i,c);
    }
    EditOps::remapSpeedCurve(before,p,index);
    return {{"clipIds",ids},{"durationMs",at-before.startOf(index)}};
}

Object modify(Context &ctx,const Object &a) {
    auto &p=ctx.p;
    const auto action=a["action"].toString();
    const int i=clipIndex(p,a["id"].toString());
    const Project old=p;
    const auto &clip=old.clips[i];
    writable(p,clip.track);
    if (action=="clip.replace") {
        auto &c=p.clips[i];
        const auto &m=p.library.at(mediaIndex(ctx,a["media"].toString()));
        if (c.isText() || (c.isAudio() && !m.hasAudio) || (!c.isAudio() && m.kind==MediaKind::Audio))
            fail("TRACK_TYPE","新素材不适用于该片段");
        c.media=m;
        c.inMs=a["in"].toInteger();
        if (c.isImage()) {
            c.freeze=c.reverse=false;
            c.speed=1;
            c.outMs=c.inMs+clip.duration();
        } else {
            c.outMs=c.inMs+clip.outMs-clip.inMs;
        }
        if ((c.freeze && c.inMs>=m.durationMs) || c.outMs>(c.isImage()||c.freeze?604800000:m.durationMs))
            fail("INVALID_RANGE","新素材没有足够时长保留原片段长度");
        c.fx.remove("audioStream");
    } else if (action=="clip.trim") {
        const auto in=a["in"].toInteger(clip.inMs),out=a["out"].toInteger(clip.outMs);
        if (in==clip.inMs && out==clip.outMs) return summary(p,i);
        if (!p.trim(i,in,out)) fail("INVALID_RANGE","裁剪超出原片范围或不足一帧");
        const auto to=EditOps::followTrim(old,p,i);
        return summary(p,to);
    } else {
        if (clip.isText() || clip.isImage() || clip.freeze) fail("TRACK_TYPE","请选择可变速、倒放的音视频片段");
        if (action=="clip.speed") {
            p.clips[i].setSpeed(a["speed"].toDouble());
            if (!clip.track) EditOps::remapFollowers(old,p);
        } else p.clips[i].reverse=a["enabled"].toBool(true);
    }
    return summary(p,i);
}
} // namespace

void registerEditing(Registry &r) {
    const QString ms="int[0,315360000000]",source="int[0,604800000]",rate="number[0.25,4]!";
    const Fields id{{"id","string!"}};
    r.add("track.add","新建轨道，返回 V4 / T3 / A5 等编号。最多 64 轨，名称可省略",
          {{"kind","enum(video|text|audio)!"},{"name","string"}},trackCommand);
    r.add("track.update","修改轨道和混音。gain=1 为原音量，pan 从左 -1 到右 1。锁定轨道先设 locked=false",
          {{"track","string!"},{"name","string"},{"locked","bool"},{"hidden","bool"},{"muted","bool"},
           {"ripple","bool"},{"height","int[16,600]"},{"gain","number[0,4]"},{"pan","number[-1,1]"},{"solo","bool"}},trackCommand);
    r.add("track.remove","删除空的自建轨道，同类后续轨道的编号会前移",{{"track","string!"}},trackCommand);
    r.add("track.reorder","交换两条轨道的层级，保留轨道编号",{{"track","string!"},{"with","string!"}},trackCommand);
    r.add("timeline.ripple","开启或关闭主轨跨轨波纹，锁定轨和取消跟随的轨道不参与",{{"enabled","bool!"}},timeline);
    r.add("timeline.range","设置入出点和循环，in/out 都为 0 时清除区间，loop 默认 false",
          {{"in",ms+"!"},{"out",ms+"!"},{"loop","bool"}},timeline);
    r.add("timeline.marker","在时间线毫秒位置 time 添加标记，remove 删除，clear 清空全部",
          {{"time",ms},{"mode","enum(add|remove|clear)"}},timeline);
    r.add("timeline.erase","波纹删除 [start,end) 并合拢主轨和跟随轨。默认使用工程入出点",
          {{"start",ms},{"end",ms}},timeline);
    r.add("timeline.close-gaps","合拢指定非主轨的全部空隙，保留重叠",{{"track","string!"}},timeline);
    r.add("timeline.split","在时间线毫秒 time 分割所有未锁定轨道并返回左右片段 ID",{{"time",ms+"!"}},split);
    r.add("clip.add","按原片 [in,out) 选段。视频默认 V1，音频默认 A3。省略 start 追加，有 start 默认放置。V1 磁吸，insert 在副轨推开后续，overwrite 覆盖指定时段",
          {{"media","string!"},{"id","string"},{"track","string"},{"start",ms},{"in",source},{"out",source},
           {"mode","enum(append|insert|overwrite|place)"}},addClip);
    r.add("clip.concat","按 media 素材 ID 数组顺序在 V1 末尾拼接，trimStart、trimEnd 指每段去掉的片头和片尾毫秒数",
          {{"media","array!"},{"trimStart",source},{"trimEnd",source}},concatenate);
    r.add("clip.reorder","按 ids 中的片段 ID 重新排列 V1，须提供完整顺序",{{"ids","array!"}},reorder);
    r.add("clip.split","在时间线毫秒 time 同步分割片段及其关联，所选片段右半段可指定 newId",
          {{"id","string!"},{"time",ms+"!"},{"newId","string"}},split);
    r.add("clip.trim","按原片毫秒 [in,out) 裁剪，未给出的一端保持不变",
          {{"id","string!"},{"in",source},{"out",source}},modify);
    r.add("clip.speed","设置绝对播放速度，1 为原速",{{"id","string!"},{"speed",rate}},modify);
    r.add("clip.reverse","设置倒放，enabled 默认为 true",{{"id","string!"},{"enabled","bool"}},modify);
    r.add("clip.curve","起点、中点、终点速度平滑插值，生成至多 24 段，原 ID 保留在首段",
          {{"id","string!"},{"begin",rate},{"middle",rate},{"end",rate}},curve);
    r.add("clip.replace","从新素材的 in 毫秒处替换，保留时间线时长、效果和关键帧",
          {{"id","string!"},{"media","string!"},{"in",source}},modify);
    r.add("clip.delete","从时间线删除片段，默认带上编组、关联和复合成员，保留素材文件",
          {{"id","string!"},{"related","bool"}},removeClips);
    r.add("clip.copy","复制到 start，默认紧接所选区间。默认复制编组和关联，单个片段可指定目标轨道",
          {{"id","string!"},{"related","bool"},{"start",ms},{"track","string"},{"newId","string"}},copyClips);
    r.add("clip.move","移动到 start 或同类轨道。V1 对齐剩余主轨最近切点。默认带上编组和关联，跨轨请设 related=false",
          {{"id","string!"},{"related","bool"},{"start",ms},{"track","string"}},moveClips);
    r.add("clip.freeze","按时间线毫秒 time 插入主轨定格，duration 默认 2000 毫秒",
          {{"id","string!"},{"time",ms+"!"},{"duration","int[1,604800000]"},{"newId","string"}},freeze);
    r.add("clip.detach","分离原声并关联，默认 A1。all=true 为各音流新建音频轨，newId 用于第一条",
          {{"id","string!"},{"track","string"},{"all","bool"},{"newId","string"}},detach);
    const Fields ids{{"ids","array!"}};
    r.add("clip.group","按片段 ID 数组编组，包含已有的关联成员",ids,bundle);
    r.add("clip.ungroup","通过成员 ID 解除整个编组",id,bundle);
    r.add("clip.link","按片段 ID 数组建立关联，移动和分割时跟随",ids,bundle);
    r.add("clip.unlink","通过成员 ID 解除整组关联",id,bundle);
    r.add("clip.compound","按片段 ID 数组创建复合片段，保留内部片段 ID，最多嵌套八层",ids,bundle);
    r.add("clip.unpack","通过成员 ID 展开最外层复合片段",id,bundle);
}
} // namespace cli
