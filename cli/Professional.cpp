#include "LiveBridge.h"
#include "EditOps.h"
#include <algorithm>
namespace cli {
namespace {
using Obj=QJsonObject;
using Arr=QJsonArray;
void writable(const Project &p,int track) {
    if(p.tracks.at(track).locked) fail("TRACK_LOCKED","请先解锁 "+trackName(p,track));
}
Obj sequences(Context &c,const Obj &a) {
    auto &p=c.p;
    const auto action=a["action"].toString();
    const auto name=a["name"].toString().trimmed();
    if(action!="sequence.list" && (name.isEmpty()||name.size()>80)) fail("INVALID_ARGUMENT","序列名称须为 1–80 个字符");
    if(action=="sequence.create"||action=="sequence.rename") {
        if(name==p.activeSequence||p.sequences.contains(name)) fail("DUPLICATE_SEQUENCE","序列已存在");
        if(action=="sequence.rename") p.activeSequence=name;
        else {
            if(p.sequences.size()>=63) fail("LIMIT","一个工程最多 64 条序列");
            auto next=std::make_shared<Project>(p);
            next->activeSequence="主序列";
            next->sequences.clear();
            if(!a["duplicate"].toBool()) {
                next->clips.clear();next->markers.clear();
                next->rangeIn=next->rangeOut=0;
                for(auto &t:next->tracks) {
                    t.locked=t.hidden=t.muted=false;
                    t.fx.remove("multicam");
                }
            }
            p.sequences.insert(name,next);
        }
    }
    if(action=="sequence.switch" || (action=="sequence.create" && a["activate"].toBool(true))) {
        if(name!=p.activeSequence) {
            auto timelines=p.sequences;
            const auto next=timelines.take(name);
            if(!next) fail("NO_SEQUENCE","没有该序列");
            auto old=std::make_shared<Project>(p);
            old->activeSequence="主序列";old->sequences.clear();
            timelines.insert(p.activeSequence,old);
            p=*next;
            p.activeSequence=name;p.sequences=std::move(timelines);
            identifyMedia(c);
        }
    } else if(action=="sequence.remove") {
        if(!p.sequences.remove(name)) fail("NO_SEQUENCE","只能移除非活动序列");
    } else if(action=="sequence.insert") {
        const auto source=p.sequences.value(name);
        if(!source || source->clips.isEmpty()) fail("NO_SEQUENCE","请选择另一条有内容的序列");
        const auto base=a["time"].toInteger(p.mainDuration());
        if(source->mainDuration()>0 && base!=p.mainDuration()) {
            const int i=p.indexAt(base);
            if(i<0||p.startOf(i)!=base) fail("INVALID_RANGE","请在主轨剪辑点插入序列");
        }
        const auto id=EditOps::newId();
        auto clips=source->clips;
        auto times=EditOps::starts(*source);
        QMap<int,int> lanes;
        for(int i=0;i<clips.size();++i) {
            auto &clip=clips[i];
            if(!clip.isText()) {
                int m=p.mediaIndex(clip.media.path);
                if(m<0) {m=p.library.size();p.library.append(clip.media);}
                clip.media=p.library.at(m);
            }
            const auto t=clip.track;
            if(t>=9 && !lanes.contains(t)) {
                int created=p.addTrack(source->trackKind(t),name+" · "+source->tracks.at(t).name);
                if(created<0) fail("TRACK_LIMIT","没有可用的轨道空间");
                auto &dst=p.tracks[created];
                const auto &src=source->tracks.at(t);
                dst.fx=src.fx;dst.fx.remove("multicam");dst.muted=src.muted;dst.hidden=src.hidden;
                lanes[t]=created;
            }
            clip.track=lanes.value(t,t);
            clip.startMs=times.at(i);
            if(clip.compoundId.count('/')>=7) fail("LIMIT","序列插入后复合片段嵌套将超过八层");
            clip.compoundId=clip.compoundId.isEmpty()?id:id+"/"+clip.compoundId;
        }
        const int first=EditOps::paste(p,clips,base);
        if(first<0) fail("TRACK_LOCKED","无法插入序列，请检查轨道锁定状态");
        identifyMedia(c);
        return {{"firstId",p.clips.at(first).id},{"inserted",clips.size()},{"time",base},{"source",name}};
    }
    Arr entries;
    auto add=[&](QString key,const Project &item) {
        entries.append(Obj{{"name",key},{"durationMs",item.duration()},{"clips",item.clips.size()}});
    };
    add(p.activeSequence,p);
    for(auto i=p.sequences.cbegin();i!=p.sequences.cend();++i) add(i.key(),*i.value());
    return {{"active",p.activeSequence},{"sequences",entries}};
}

// Both offsets refer to playback direction, including reverse clips.
void edge(Project &p,int i,qint64 leading,qint64 trailing) {
    const auto old=p.clips.at(i);
    writable(p,old.track);
    const auto duration=old.duration()+trailing-leading;
    if(duration<1) fail("INVALID_TRIM","修剪将移除整个片段");
    const auto left=qRound64(leading*old.speed),right=qRound64(trailing*old.speed);
    auto in=old.inMs+(old.reverse?-right:left),out=old.outMs+(old.reverse?-left:right);
    if(old.isImage() || old.isText() || old.freeze) {
        in=old.inMs;out=in+qRound64(duration*old.speed);
    }
    if(!p.trim(i,in,out) || p.clips.at(i).duration()!=duration)
        fail("INVALID_TRIM","可用素材余量不足，或移动量无法与当前速度对齐");
    if(old.track) p.clips[i].startMs+=leading;
}
Obj precision(Context &c,const Obj &a) {
    auto &p=c.p;
    const auto action=a["action"].toString();
    const int i=clipIndex(p,a["id"].toString());
    const auto clip=p.clips.at(i);
    writable(p,clip.track);
    const auto delta=a["deltaMs"].toInteger();
    if(!delta) fail("INVALID_ARGUMENT","deltaMs 不能为零");
    if(action=="clip.slip") {
        if(clip.isText()||clip.isImage()||clip.freeze ||clip.inMs+delta<0||clip.outMs+delta>clip.media.durationMs)
            fail("INVALID_TRIM","滑移超出原始素材范围");
        p.clips[i].inMs+=delta;p.clips[i].outMs+=delta;
    } else {
        const auto times=EditOps::starts(p);
        int left=-1,right=-1;
        for(int j=0;j<p.clips.size();++j) {
            if(j==i || p.clips.at(j).track!=clip.track) continue;
            if(action=="clip.slide" && times.at(j)+p.clips.at(j).duration()==times.at(i)) {
                if(left!=-1) fail("AMBIGUOUS","左侧相邻片段不唯一");
                left=j;
            }
            if(times.at(j)==times.at(i)+clip.duration()) {
                if(right!=-1) fail("AMBIGUOUS","右侧相邻片段不唯一");
                right=j;
            }
        }
        if(right<0 || (action=="clip.slide" && left<0)) fail("NO_NEIGHBOR","请在连续相邻的片段间修剪");
        edge(p,left<0?i:left,0,delta);
        edge(p,right,delta,0);
        if(left>=0 && clip.track) p.clips[i].startMs+=delta;
    }
    return {{"id",clip.id},{"start",p.startOf(i)},{"in",p.clips.at(i).inMs},{"out",p.clips.at(i).outMs}};
}
Obj splitAudio(Context &c,const Obj &a,const Registry &r) {
    auto &p=c.p;
    const auto id=a["id"].toString();
    const int i=clipIndex(p,id);
    const auto start=p.startOf(i);
    const auto ms=a["duration"].toInteger();
    const bool lead=a["mode"]=="J";
    if(lead && start<ms) fail("INVALID_RANGE","J 剪不能早于工程起点");
    auto params=a;
    params.remove("duration");params.remove("mode");params["action"]="clip.detach";
    auto result=r.get("clip.detach").handler(c,params);
    const int sound=clipIndex(p,result["clipId"].toString());
    edge(p,sound,lead?-ms:0,lead?0:ms);
    result["start"]=p.startOf(sound);result["end"]=p.startOf(sound)+p.clips.at(sound).duration();
    return result;
}

Obj multicam(Context &c,const Obj &a) {
    auto &p=c.p;
    const auto cuts=a["cuts"].toArray();
    if(cuts.isEmpty() || cuts.size()>5000) fail("INVALID_ARGUMENT","请提供 1–5000 个切机点");
    const auto master=trackIndex(p,a["master"].toString("V1"));
    if(p.trackKind(master)!=0) fail("TRACK_TYPE","请选择视频主机位");
    int output=-1;
    for(int t=9;t<p.tracks.size();++t)
        if(p.trackKind(t)==0 && p.tracks.at(t).fx.value("multicam").toBool()) {output=t;break;}
    if(output<0) output=p.addTrack(0,"多机位成片");
    if(output<0) fail("TRACK_LIMIT","没有多机位成片轨道空间");
    writable(p,output);
    if(master==output) fail("INVALID_TRACK","成片轨不能作为主机位");
    QSet<int> cameras{master};
    QVector<QPair<qint64,int>> points;
    for(const auto &item:cuts) {
        const auto cut=item.toObject();
        const auto time=cut["time"].toInteger(-1);
        const auto t=trackIndex(p,cut["track"].toString());
        if(cut.size()!=2||t==output||p.trackKind(t)!=0 || (points.isEmpty()?time!=0:time<=points.last().first))
            fail("INVALID_CUT","机位须为视频轨，切点从 0 开始严格递增");
        points.append({time,t});cameras.insert(t);
    }
    QMap<int,QVector<int>> sources;
    qint64 end=0;
    const auto times=EditOps::starts(p);
    for(int i=0;i<p.clips.size();++i) {
        const auto &clip=p.clips.at(i);
        if(!cameras.contains(clip.track)) continue;
        sources[clip.track].append(i);
        if(clip.track==master) end=qMax(end,times[i]+clip.duration());
    }
    end=a["end"].toInteger(end);
    if(end<=points.last().first) fail("INVALID_RANGE","切点超出结束时间");
    for(auto &lane:sources)
        std::sort(lane.begin(),lane.end(),[&](int i,int j){return times[i]<times[j];});
    QVector<Clip> program;
    QMap<int,int> cursor;
    for(int i=0;i<points.size();++i) {
        auto [time,t]=points.at(i);
        const auto stop=i+1<points.size()?points.at(i+1).first:end;
        const auto &lane=sources[t];
        int &j=cursor[t];
        while(time<stop) {
            while(j<lane.size() && times.at(lane[j])+p.clips.at(lane[j]).duration()<=time) ++j;
            if(j>=lane.size() || times.at(lane[j])>time) fail("CAMERA_GAP",trackName(p,t)+" 在 "+timeCode(time)+" 没有可用画面");
            const int index=lane[j];
            const auto begin=times.at(index);
            const auto until=begin+p.clips.at(index).duration();
            const auto limit=qMin(stop,until);
            if(j+1<lane.size() && times.at(lane[j+1])<limit) fail("AMBIGUOUS","所选机位存在重叠片段");
            Project tmp;
            auto piece=p.clips.at(index);
            piece.track=0;
            tmp.fps=p.fps;tmp.clips.append(piece);
            if(time!=begin||limit!=until) edge(tmp,0,time-begin,limit-until);
            piece=tmp.clips.first();
            piece.id=EditOps::newId();piece.track=output;piece.startMs=time;
            piece.linkId.clear();piece.groupId.clear();piece.compoundId.clear();piece.transition.clear();
            piece.volume=0;for(auto &k:piece.keys) k.volume=0;
            piece.fx["camera"]=trackName(p,t);
            program.append(piece);
            time=limit;
        }
    }
    for(int t:cameras) writable(p,t);
    for(int i=p.clips.size()-1;i>=0;--i) if(p.clips.at(i).track==output) {
        if(!p.clips.at(i).fx.contains("camera")) fail("TRACK_OCCUPIED","成片轨包含手动添加的片段，请先移走");
        p.clips.removeAt(i);
    }
    for(int t:cameras) {p.tracks[t].hidden=true;p.tracks[t].muted=t!=master;}
    auto &dst=p.tracks[output];
    dst.fx["multicam"]=true;dst.fx["cuts"]=cuts.toVariantList();dst.fx["master"]=trackName(p,master);
    dst.hidden=false;dst.muted=true;
    p.clips+=program;
    return {{"program",trackName(p,output)},{"clips",program.size()},{"end",end}};
}
}
void registerPro(Registry &r) {
    const Fields name{{"name","string!"}};
    r.add("sequence.list","查看当前序列和各序列长度。",{},sequences,false);
    r.add("sequence.create","创建空序列并保留素材库，可 duplicate 复制当前序列，activate 默认开启。",
        {{"name","string!"},{"duplicate","bool"},{"activate","bool"}},sequences);
    r.add("sequence.rename","重命名当前序列。",name,sequences);
    r.add("sequence.switch","切换序列，自动保留当前序列。",name,sequences);
    r.add("sequence.remove","移除非活动序列。",name,sequences);
    r.add("sequence.insert","按主轨剪辑点插入另一序列的复合快照，默认追加，独立于后续修改。",{{"name","string!"},{"time","int[0,604800000]"}},sequences);
    const Fields delta{{"id","string!"},{"deltaMs","int[-604800000,604800000]!"}};
    r.add("clip.slip","滑移源入点和出点，保持位置、时长与关键帧。",delta,precision);
    r.add("clip.roll","滚动修剪此片段与右侧片段的剪辑点，正值向右。",delta,precision);
    r.add("clip.slide","滑动中间片段，两侧相邻片段自动修剪。",delta,precision);
    r.add("clip.jl","分离原声，J 向前扩展或 L 向后扩展，需有源素材余量。",
        {{"id","string!"},{"mode","enum(J|L)!"},{"duration","int[1,604800000]!"},{"track","string"},{"newId","string"}},
        [&r](Context &c,const Obj &a){return splitAudio(c,a,r);});
    r.add("multicam.cut","按已同步视频轨重建静音成片轨，保留主机位原声。cuts 传递从零开始的 {time,track} 列表，默认结束于主机位末尾。",
        {{"cuts","array!"},{"master","string"},{"end","int[1,604800000]"}},multicam);
}
}
