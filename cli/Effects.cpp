#include "Cli.h"
#include "AVTools.h"
#include "EditOps.h"
#include "SubtitleTools.h"
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <type_traits>
#include <variant>

namespace cli {
namespace {
using Json = QJsonObject;
using Params = QMap<QString,QString>;
enum Group {
    Position=1, Crop=2, Color=4, Effects=8, Text=16, Sound=32, Transition=64,
    Keys=128, Speed=256
};

// A single, closed list controls the schema, assignment and selective copy.
// An empty member means a known option in Clip::fx, never a raw filter string.
struct Field {
    int group;
    QString name, type;
    std::variant<std::monostate,double Clip::*,int Clip::*,bool Clip::*,QString Clip::*> member{};
};
const Field fields[]={
    {Position,"x","number[-5,5]",&Clip::x},
    {Position,"y","number[-5,5]",&Clip::y},
    {Position,"scale","number[0.01,10]",&Clip::scale},
    {Position,"rotation","number[-3600,3600]",&Clip::rotation},
    {Position,"opacity","number[0,1]",&Clip::opacity},
    {Crop,"cropLeft","number[0,0.98]",&Clip::cropLeft},
    {Crop,"cropTop","number[0,0.98]",&Clip::cropTop},
    {Crop,"cropRight","number[0,0.98]",&Clip::cropRight},
    {Crop,"cropBottom","number[0,0.98]",&Clip::cropBottom},
    {Crop,"flipH","bool",&Clip::flipH},
    {Crop,"flipV","bool",&Clip::flipV},
    {Color,"brightness","number[-1,1]",&Clip::brightness},
    {Color,"contrast","number[0,4]",&Clip::contrast},
    {Color,"saturation","number[0,4]",&Clip::saturation},
    {Color,"temperature","number[-1,1]",&Clip::temperature},
    {Color,"hue","number[-360,360]",&Clip::hue},
    {Color,"exposure","number[-3,3]",&Clip::exposure},
    {Color,"lut","string",&Clip::lut},
    {Color,"lutStrength","number[0,1]",&Clip::lutStrength},
    {Effects,"blur","number[0,100]",&Clip::blur},
    {Effects,"sharpen","number[0,5]",&Clip::sharpen},
    {Effects,"vignette","number[0,1]",&Clip::vignette},
    {Effects,"mosaic","int[0,200]",&Clip::mosaic},
    {Effects,"mask","enum(none|rect|circle|linear|polygon)",&Clip::mask},
    {Effects,"feather","number[0,1]",&Clip::feather},
    {Effects,"chroma","string",&Clip::chroma},
    {Effects,"similarity","number[0.01,1]",&Clip::similarity},
    {Effects,"region","bool"},
    {Effects,"regionX","number[0,1]"},
    {Effects,"regionY","number[0,1]"},
    {Effects,"regionW","number[0.005,1]"},
    {Effects,"regionH","number[0.005,1]"},
    {Effects,"maskInvert","bool"},
    {Effects,"polygon","array"},
    {Effects,"tracking","array"},
    {Effects,"blend","enum(normal|multiply|screen|overlay|softlight|addition|difference)"},
    {Effects,"stabilize","bool"},
    {Effects,"optical","bool"},
    {Sound,"volume","number[0,4]",&Clip::volume},
    {Sound,"fadeInMs","int[0,3600000]",&Clip::fadeInMs},
    {Sound,"fadeOutMs","int[0,3600000]",&Clip::fadeOutMs},
    {Sound,"denoise","bool",&Clip::denoise},
    {Sound,"normalize","bool",&Clip::normalize},
    {Sound,"duck","bool",&Clip::duck},
    {Sound,"audioStream","int[0,1023]"},
    {Sound,"pan","number[-1,1]"},
    {Sound,"bass","number[-18,18]"},
    {Sound,"middle","number[-18,18]"},
    {Sound,"treble","number[-18,18]"},
    {Sound,"pitch","number[-12,12]"},
    {Sound,"compressor","bool"},
    {Sound,"limiter","bool"},
    {Sound,"voiceFx","enum(none|phone|echo|room|robot)"},
    {Text,"font","string",&Clip::font},
    {Text,"fontSize","int[0,500]",&Clip::fontSize},
    {Text,"textColor","string",&Clip::textColor},
    {Text,"textBackground","string",&Clip::textBackground},
    {Text,"outlineColor","string",&Clip::outlineColor},
    {Text,"outline","int[0,40]",&Clip::outline},
    {Text,"shadow","bool",&Clip::shadow},
    {Text,"highlight","bool",&Clip::highlight},
    {Text,"animation","enum(none|fade|slide|zoom|typewriter|bounce|scroll)",&Clip::animation},
    {Transition,"transition","enum(none|fade|dissolve|slideleft|zoomin|fadewhite|fadeblack|cross)",&Clip::transition},
    {Transition,"transitionMs","int[0,60000]",&Clip::transitionMs}
};

Params options(int groups,Params params={}) {
    for (const auto &f:fields) if (groups&f.group) params.insert(f.name,f.type);
    return params;
}
void require(bool ok,const QString &reason) {
    if (!ok) fail("INVALID_ARGUMENT",reason);
}
void unlocked(const Project &p,int track) {
    if (p.tracks.at(track).locked) fail("TRACK_LOCKED",trackName(p,track)+" 已锁定");
}
int textTrack(const Project &p,const Json &a,QString fallback="T1",bool write=true) {
    const int i=trackIndex(p,a["track"].toString(fallback));
    require(p.trackKind(i)==1,"目标必须是文字轨");
    if (write) unlocked(p,i);
    return i;
}
bool pendingCues(const Context &ctx,int track) {
    return ctx.dry && ctx.pendingRecognition &&
        (track==3 || (track<0 && !ctx.p.tracks.at(3).hidden));
}
bool isCue(const Clip &c) {
    return c.isText() && !c.fx.contains("shape") && !c.fx.value("adjustment").toBool();
}
void setText(Clip &c,const QString &s) {
    require(c.isText()? !s.trimmed().isEmpty() && s.size()<=16384 : !c.isAudio() && s.size()<=100,
            "独立文字必须为 1 至 16384 字，片段字幕最多 100 字且需画面");
    c.caption=s;
    c.fx.remove("glyphMs");
    c.fx.remove("asr");
}
QVector<int> selection(const Project &p,const Json &a) {
    require(a.contains("id")!=a.contains("ids"),"请指定 id 或 ids 数组，二选一");
    const auto ids=a.contains("id")?QJsonArray{a["id"]}:a["ids"].toArray();
    require(!ids.isEmpty(),"ids 不能为空");
    QSet<QString> seen;
    QVector<int> result;
    for (const auto v:ids) {
        const QString id=v.toString();
        require(!id.isEmpty() && !seen.contains(id),"片段 ID 需为不重复的非空字符串");
        seen.insert(id);
        const int i=clipIndex(p,id);
        unlocked(p,p.clips.at(i).track);
        result<<i;
    }
    return result;
}
Json changed(const Project &p,const QVector<int> &indices) {
    QJsonArray ids;
    for (int i:indices) ids.append(p.clips.at(i).id);
    Json result{{"ids",ids},{"count",ids.size()}};
    if (ids.size()==1) result.insert("clipId",ids.first());
    return result;
}
void checkPoints(const QJsonArray &arr,bool path,qint64 duration) {
    if (arr.isEmpty()) return;
    require(path ? arr.size()>=2 && arr.size()<=256 : arr.size()>=3 && arr.size()<=128,
            path?"tracking 需要 2 至 256 个点":"polygon 需要 3 至 128 个点");
    qint64 last=-1;
    for (const auto v:arr) {
        const auto point=v.toArray();
        require(point.size()==(path?3:2),"顶点需为 [x,y]，跟踪点需为 [源时间毫秒,x,y]");
        if (path) {
            const auto ms=point[0].toInteger(-1);
            require(ms>last && ms<=duration,"跟踪点源时间须递增且位于素材内");
            last=ms;
        }
        for (int j=path?1:0;j<point.size();++j)
            require(point[j].toDouble(-1)>=0 && point[j].toDouble(-1)<=1,"顶点坐标应在 [0,1] 内");
    }
}
void checkClip(const Clip &c) {
    require(c.cropLeft+c.cropRight<=.98 && c.cropTop+c.cropBottom<=.98,"每个方向至少保留 2% 画面");
    require(c.mask!="polygon" || c.fx.value("polygon").toList().size()>=3,"多边形蒙版缺少顶点");
    require(c.fx.value("audioStream").toInt()<qMax(c.media.audioStreams,1),"指定音频流不存在，编号从 0 开始");
    require(!(c.track==6 && c.duck),"A2 是自动避让的配音源");
    require(!(c.isImage()||c.isText()||c.freeze) ||
            (!c.fx.value("stabilize").toBool() && !c.fx.value("optical").toBool()),"防抖或光流插帧需要动态视频");
    require(c.font.size()<=256 && !c.font.trimmed().isEmpty(),"请输入有效的字体名");
    require(QColor(c.textColor).isValid() && QColor(c.outlineColor).isValid() && QColor(c.textBackground).isValid(),
            "请使用有效的 #RRGGBB 或 #AARRGGBB 颜色");
    static const QRegularExpression chroma("^#[0-9A-Fa-f]{6}$");
    require(c.chroma.isEmpty() || chroma.match(c.chroma).hasMatch(),"抠像颜色请使用 #RRGGBB");
}
void checkCross(const Project &p,int index) {
    const auto &c=p.clips.at(index);
    if (c.transition!="cross") return;
    int prev=index-1;
    while (prev>=0 && p.clips.at(prev).track) --prev;
    require(!c.track && prev>=0,"动态交叉溶解需要前一个主轨片段");
    const auto &source=p.clips.at(prev);
    const auto handle=source.reverse ? source.inMs : source.media.durationMs-source.outMs;
    require(source.isImage() || source.freeze ||
            handle>=qRound64(qMin<qint64>(c.duration(),c.transitionMs)*source.speed),
            "前段片尾余量不足，请先缩短前段或减小转场时长");
}
void applyField(Clip &c,const Field &f,const QJsonValue &value) {
    if (f.group==Sound) require(c.media.hasAudio && !c.freeze,"该片段无音频 "+c.id);
    else require(!c.isAudio(),"音频片段不能设置画面属性 "+c.id);
    if (c.fx.value("adjustment").toBool()) {
        require(f.group==Color || QStringList{"opacity","blur","sharpen","mosaic","vignette"}.contains(f.name),
                "调整图层不支持 "+f.name);
    }
    std::visit([&](auto member) {
        using Member=decltype(member);
        if constexpr (std::is_same_v<Member,std::monostate>) {
            if (value.isArray()) checkPoints(value.toArray(),f.name=="tracking",c.media.durationMs);
            if ((value.isArray() && value.toArray().isEmpty()) || value.toString()=="none" || value.toString()=="normal" ||
                (value.isBool()&&!value.toBool())) c.fx.remove(f.name);
            else c.fx.insert(f.name,value.toVariant());
        } else if constexpr (std::is_same_v<Member,QString Clip::*>) {
            auto s=value.toString();
            if (s=="none" && (f.type.startsWith("enum")||f.name=="chroma"||f.name=="lut")) s.clear();
            if (f.name=="lut" && !s.isEmpty()) {
                const QFileInfo file(s);
                require(file.isFile() && file.isReadable() && file.suffix().toLower()=="cube","需要可读的本地 .cube 文件");
                s=file.absoluteFilePath();
            }
            c.*member=s;
        } else if constexpr (std::is_same_v<Member,double Clip::*>) c.*member=value.toDouble();
        else if constexpr (std::is_same_v<Member,int Clip::*>) c.*member=value.toInt();
        else c.*member=value.toBool();
    },f.member);
}
void setMotion(Clip &c,const QString &preset) {
    require(!c.isAudio() && !c.fx.value("adjustment").toBool(),"运动预设仅用于画面");
    c.keys.clear();
    if (preset=="clear") return;
    auto a=c.at(0),b=c.at(c.duration());
    if (preset=="in") b.scale=qMin(10.,b.scale*1.3);
    if (preset=="out") a.scale=qMin(10.,a.scale*1.3);
    if (preset=="pan") {a.x=-.12;b.x=.12;}
    if (preset=="fade") {
        require(b.ms>=3,"淡入淡出需要至少 3 毫秒");
        auto middle=a; middle.ms=qMin<qint64>(500,b.ms/3);
        auto tail=middle; tail.ms=b.ms-middle.ms;
        a.opacity=b.opacity=0;
        c.keys={a,middle,tail,b};
    } else c.keys={a,b};
}
bool patch(Clip &c,const Json &a) {
    bool touched=false;
    if (a.contains("preset")) {
        require(!c.isAudio(),"调色预设仅用于画面");
        const auto s=a["preset"].toString();
        c.brightness=s=="warm"?.04:0;
        c.contrast=s=="film"?1.24:1;
        c.saturation=s=="mono"?0:s=="film"?.78:1;
        c.temperature=s=="warm"?.2:s=="cool"?-.2:0;
        c.hue=c.exposure=0;
        c.vignette=s=="film"?.3:0;
        touched=true;
    }
    for (const auto &f:fields) if (a.contains(f.name)) {
        applyField(c,f,a[f.name]);
        touched=true;
    }
    if (a.contains("tracking") && !a["tracking"].toArray().isEmpty()) {
        require(!a.contains("region") || a["region"].toBool(),"跟踪路径需要开启 region");
        c.fx["region"]=true;
    }
    if (a.contains("caption")) {
        require(!c.isText()||isCue(c),"图形和调整图层不支持字幕");
        setText(c,a["caption"].toString());
        touched=true;
    }
    if (a.contains("motion")) {
        setMotion(c,a["motion"].toString());
        touched=true;
    }
    checkClip(c);
    return touched;
}
Json update(Context &ctx,const Json &input) {
    auto &p=ctx.p;
    const auto ids=selection(p,input);
    auto a=input;
    if (a["action"]=="clip.transition") {
        a["transition"]=input["type"];
        if (input.contains("duration")) a["transitionMs"]=input["duration"];
    }
    for (int i:ids) {
        require(patch(p.clips[i],a),"请提供要修改的属性");
        if (a.contains("transition")||a.contains("transitionMs")) checkCross(p,i);
    }
    return changed(p,ids);
}
Json copyAttributes(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const auto source=p.clips.at(clipIndex(p,a["source"].toString()));
    const auto ids=selection(p,a);
    static const QMap<QString,int> groups={{"transform",Position},{"crop",Crop},{"color",Color},{"effects",Effects},
        {"text",Text},{"audio",Sound},{"transition",Transition},{"keys",Keys},{"speed",Speed}};
    int mask=0;
    for (const auto key:a["groups"].toArray()) {
        require(groups.contains(key.toString()),"未知属性组 "+key.toString());
        mask|=groups.value(key.toString());
    }
    require(mask!=0,"请指定要复制的属性组");
    const Project before=p;
    for (int i:ids) {
        auto &c=p.clips[i];
        if (mask&(Position|Crop|Color|Effects|Text|Transition))
            require(!c.isAudio() && !source.isAudio(),"复制画面属性需要两个画面片段");
        if (mask&Sound) require(c.media.hasAudio && !c.freeze && source.media.hasAudio && !source.freeze,"复制音频属性需要两个有声片段");
        if (mask&Speed) {
            require(!c.isText() && !c.isImage() && !c.freeze && !source.isText() && !source.isImage() && !source.freeze,"无法复制速度");
            c.setSpeed(source.speed);
            c.reverse=source.reverse;
        }
        for (const auto &f:fields) if (mask&f.group) {
            std::visit([&](auto member) {
                if constexpr (std::is_same_v<decltype(member),std::monostate>) {
                    if (source.fx.contains(f.name)) c.fx[f.name]=source.fx.value(f.name);
                    else c.fx.remove(f.name);
                } else c.*member=source.*member;
            },f.member);
        }
        if (mask&Keys) {
            c.keys=source.keys;
            for (auto &key:c.keys) key.ms=qRound64(key.ms*double(c.duration())/source.duration());
            c.keys.erase(std::unique(c.keys.begin(),c.keys.end(),[](const auto &x,const auto &y){return x.ms==y.ms;}),c.keys.end());
        }
        checkClip(c);
    }
    if (mask&Transition) for (int i:ids) checkCross(p,i);
    if (mask&Speed) EditOps::remapFollowers(before,p);
    return changed(p,ids);
}

Json keyframe(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    auto &c=p.clips[clipIndex(p,a["id"].toString())];
    unlocked(p,c.track);
    require(!c.fx.value("adjustment").toBool(),"调整图层不支持关键帧");
    const auto action=a["action"].toString();
    const auto ms=a["time"].toInteger();
    if (action=="keyframe.clear") c.keys.clear();
    else {
        require(ms<=c.duration(),"关键帧时间超出片段时长");
        auto state=c.at(ms);
        auto it=std::lower_bound(c.keys.begin(),c.keys.end(),ms,[](const auto &k,qint64 t){return k.ms<t;});
        const bool exists=it!=c.keys.end() && it->ms==ms;
        if (action=="keyframe.remove") {
            require(exists,"该时间没有关键帧");
            c.keys.erase(it);
        } else {
            if (c.isAudio()) for (auto name:{"x","y","scale","opacity","rotation"})
                require(!a.contains(name),"音频关键帧仅支持 volume");
            if (a.contains("volume")) require(c.media.hasAudio && !c.freeze,"该片段没有声音");
            state.x=a["x"].toDouble(state.x);state.y=a["y"].toDouble(state.y);
            state.scale=a["scale"].toDouble(state.scale);
            state.rotation=a["rotation"].toDouble(state.rotation);
            state.opacity=a["opacity"].toDouble(state.opacity);
            state.volume=a["volume"].toDouble(state.volume);
            auto ease=a["easing"].toString(exists?it->easing:QString{});
            if (a.contains("y1") || a.contains("y2")) require(ease=="cubic","控制点需搭配 easing=cubic");
            if (ease=="linear") ease.clear();
            if (ease=="cubic") ease=QString("cubic:%1:%2").arg(a["y1"].toDouble(0)).arg(a["y2"].toDouble(1));
            state.easing=ease;
            require(exists || c.keys.size()<1024,"关键帧数量达到上限");
            if (exists) *it=state; else c.keys.insert(it,state);
        }
    }
    return {{"clipId",c.id},{"keyframes",c.keys.size()}};
}

Json follow(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const int source=clipIndex(p,a["source"].toString());
    const int follower=clipIndex(p,a["id"].toString());
    const auto &src=p.clips.at(source);
    const auto &dst=p.clips.at(follower);
    unlocked(p,dst.track);
    require(!src.track && !src.reverse && !src.isImage() && !src.freeze && dst.track && !dst.isAudio() &&
            !dst.fx.value("adjustment").toBool(),"请指定正放的主轨视频和叠加画面或文字");
    const auto path=a.contains("tracking")?a["tracking"].toArray():QJsonArray::fromVariantList(src.fx.value("tracking").toList());
    checkPoints(path,true,src.media.durationMs);
    require(AVAnalysis::applyTrack(p,source,follower,path.toVariantList()),"至少需要两个重叠时段内的跟踪点，最多生成 512 个关键帧");
    return {{"clipId",p.clips.at(follower).id},{"keyframes",p.clips.at(follower).keys.size()}};
}

Json crossfade(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const int from=clipIndex(p,a["from"].toString()),to=clipIndex(p,a["to"].toString());
    auto &first=p.clips[from];
    auto &second=p.clips[to];
    unlocked(p,first.track);
    unlocked(p,second.track);
    const int ms=a["duration"].toInt();
    require(from!=to && first.isAudio() && second.isAudio(),"请选择两个不同的独立音频片段");
    require(ms<=qMin(first.duration(),second.duration()),"交叉淡化时间不能超过较短片段的时长");
    first.fadeOutMs=second.fadeInMs=ms;
    second.startMs=first.startMs+first.duration()-ms;
    require(second.startMs<=315360000000LL,"第二段起点超出工程范围");
    return {{"from",first.id},{"to",second.id},{"startMs",second.startMs},{"durationMs",ms}};
}
void timing(Clip &c,const Json &a) {
    const auto start=a["start"].toInteger(c.startMs);
    require(!(a.contains("end") && a.contains("duration")),"end 和 duration 不能同时传入");
    const auto duration=a.contains("end") ? a["end"].toInteger()-start : a["duration"].toInteger(c.duration());
    require(duration>0 && duration<=604800000,"文字结束时间应晚于起点，时长最多七天");
    if (duration!=c.duration()) {
        c.fx.remove("glyphMs");
        for (auto &key:c.keys) key.ms=qRound64(key.ms*double(duration)/c.duration());
        c.keys.erase(std::unique(c.keys.begin(),c.keys.end(),[](const auto &x,const auto &y){return x.ms==y.ms;}),c.keys.end());
        c.inMs=0;
        c.outMs=duration;
        c.speed=1;
    }
    c.startMs=start;
    c.fx.remove("asr");
}
Json addLayer(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const auto action=a["action"].toString();
    Clip c;
    c.id=newClipId(p,a["id"].toString());
    c.track=textTrack(p,a,action=="subtitle.add"?"T1":"T2");
    c.media={"",604800000,0,0,false,MediaKind::Text};
    c.outMs=3000;
    timing(c,a);
    if (action=="shape.add") {
        const QStringList kinds={"arrow","circle","rect","line","highlight"};
        c.fx["shape"]=int(kinds.indexOf(a["type"].toString())+1);
        c.fx["stroke"]=a["stroke"].toInt(8);
        c.caption=a["type"].toString();
    } else if (action=="adjustment.add") {
        c.fx["adjustment"]=true;
        c.caption="调整图层";
    } else {
        setText(c,a["text"].toString());
        if (action=="title.add") {
            c.fx["title"]=true;
            c.fontSize=84;c.outline=3;c.textBackground="#00000000";c.shadow=true;
        } else c.y=.34;
    }
    patch(c,a);
    p.clips<<c;
    return {{"clipId",c.id},{"track",trackName(p,c.track)},{"startMs",c.startMs},{"durationMs",c.duration()}};
}
Json editSubtitle(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const bool style=a["action"]=="subtitle.style";
    QVector<int> ids;
    if (style && a.contains("track")) {
        require(!a.contains("id") && !a.contains("ids"),"track 和 id/ids 不能同时指定");
        const int track=textTrack(p,a);
        if (pendingCues(ctx,track)) {
            // Check style values without inventing a cue or assuming a transcript.
            Clip sample;
            sample.media.kind=MediaKind::Text;
            sample.track=track;
            require(patch(sample,a),"请指定文字、时间或样式");
            return {{"deferred",true}};
        }
        const auto rows=p.subtitleRows(track);
        for (const auto &row:rows) ids<<row.second;
        require(!ids.isEmpty(),"目标文字轨没有字幕");
    } else ids=selection(p,a);
    for (const auto i:ids) {
        auto &c=p.clips[i];
        require(isCue(c),"请选择字幕或标题 "+c.id);
        const bool timed=a.contains("start") || a.contains("end") || a.contains("duration");
        if (timed) timing(c,a);
        if (a.contains("text")) setText(c,a["text"].toString());
        require(patch(c,a)||timed||a.contains("text"),"请指定文字、时间或样式");
    }
    return changed(p,ids);
}
Json replaceText(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const int track=textTrack(p,a);
    const auto find=a["find"].toString(),replacement=a["replace"].toString();
    require(!find.isEmpty(),"查找内容不能为空");
    if (pendingCues(ctx,track)) return {{"deferred",true}};
    const auto rows=p.subtitleRows(track);
    QVector<int> ids;
    for (const auto &row:rows) {
        auto &c=p.clips[row.second];
        if (!c.caption.contains(find)) continue;
        const qint64 extra=replacement.size()-find.size();
        if (extra>0) {
            qint64 len=c.caption.size();
            for (qsizetype pos=0;(pos=c.caption.indexOf(find,pos))>=0;pos+=find.size()) {
                len+=extra;
                require(len<=16384,"替换后字幕过长 "+c.id);
            }
        }
        setText(c,QString(c.caption).replace(find,replacement));
        ids<<row.second;
    }
    return changed(p,ids);
}
Json splitText(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const int i=clipIndex(p,a["id"].toString());
    const auto c=p.clips.at(i);
    unlocked(p,c.track);
    require(isCue(c),"请选择字幕或标题");
    require(!(a.contains("index") && a.contains("limit")),"index 和 limit 不能同时使用");
    QVector<int> cuts;
    if (a.contains("index")) {
        const int index=a["index"].toInt();
        require(index<c.caption.size(),"断句位置超出文字范围");
        QTextBoundaryFinder chars(QTextBoundaryFinder::Grapheme,c.caption);
        chars.setPosition(index);
        require(chars.isAtBoundary(),"请在完整的字符之间断句");
        cuts<<index;
    } else cuts=captionBreaks(c.caption,a["limit"].toInt(22));
    auto parts=splitCaption(c,cuts);
    require(parts.size()>1,"当前断点不能分句，请检查文字长度和时长");
    p.clips.removeAt(i);
    QVector<int> indices;
    for (int j=0;j<parts.size();++j) {
        auto &part=parts[j];
        if (!c.keys.isEmpty()) {
            const auto offset=part.startMs-c.startMs;
            auto start=c.at(offset),end=c.at(offset+part.duration());
            start.ms=0;end.ms=part.duration();
            part.keys={start};
            for (auto k:c.keys) if (k.ms>offset && k.ms<offset+part.duration()) {
                k.ms-=offset;
                part.keys<<k;
            }
            part.keys<<end;
            require(part.keys.size()<=1024,"断句后关键帧超过上限");
        }
        p.clips.insert(i+j,part);
        indices<<i+j;
    }
    return changed(p,indices);
}
Json mergeText(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const int i=clipIndex(p,a["id"].toString());
    auto &c=p.clips[i];
    unlocked(p,c.track);
    require(isCue(c),"请选择字幕或标题");
    const auto rows=p.subtitleRows(c.track);
    int j=-1;
    for (int n=1;n<rows.size();++n) if (rows[n-1].second==i) { j=rows[n].second; break; }
    require(j>=0,"同轨没有下一条字幕");
    const auto next=p.clips.at(j);
    require(c.compoundId==next.compoundId && c.groupId==next.groupId && c.linkId==next.linkId,
            "不能合并不同编组或关联的字幕");
    const auto end=qMax(c.startMs+c.duration(),next.startMs+next.duration());
    setText(c,c.caption+a["separator"].toString("\n")+next.caption);
    timing(c,{{"end",end}});
    const auto id=c.id;
    p.clips.removeAt(j);
    return {{"clipId",id},{"removed",next.id},{"endMs",end}};
}

Json readText(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const auto track=textTrack(p,a);
    const auto path=a["file"].toString();
    const auto offset=a["offset"].toInteger();
    const bool bilingual=a["action"]=="subtitle.bilingual";
    if (ctx.dry && ctx.planned(path)) return {{"deferred",true},{"file",path}};
    QVector<Clip> cues;
    QString error;
    if (!readSubtitles(ctx.input(path),cues,error)) fail("SUBTITLE_READ_FAILED",error);
    for (auto &cue:cues) {
        cue.startMs+=offset;
        require(cue.startMs>=0 && cue.startMs<=315360000000LL,"偏移后字幕时间越界");
        cue.track=track;
    }
    QVector<int> written;
    if (bilingual) {
        if (pendingCues(ctx,track)) return {{"deferred",true}};
        const auto rows=p.subtitleRows(track);
        std::stable_sort(cues.begin(),cues.end(),[](const auto &x,const auto &y){return x.startMs<y.startMs;});
        int first=0;
        for (const auto &row:rows) {
            auto &dst=p.clips[row.second];
            while (first<cues.size() && cues.at(first).startMs+cues.at(first).duration()<=dst.startMs) ++first;
            auto text=dst.caption;
            for (int j=first;j<cues.size() && cues.at(j).startMs<dst.startMs+dst.duration();++j) {
                const auto &src=cues.at(j);
                const auto overlap=qMin(dst.startMs+dst.duration(),src.startMs+src.duration())-qMax(dst.startMs,src.startMs);
                if (2*overlap>=qMin(dst.duration(),src.duration()) && !text.contains(src.caption)) {
                    text+=(text==dst.caption?"\n":" ")+src.caption;
                    require(text.size()<=16384,"合并后文字过长 "+dst.id);
                }
            }
            if (text==dst.caption) continue;
            setText(dst,text);
            written<<row.second;
        }
        require(!written.isEmpty(),"没有匹配到可追加的译文");
    } else {
        // Large imports should not scan the growing timeline for each new ID.
        QSet<QString> used;
        for (const auto &clip:std::as_const(p.clips)) used.insert(clip.id);
        int n=int(p.clips.size());
        for (auto &cue:cues) {
            do {cue.id=QString("c%1").arg(++n,3,10,QChar('0'));} while (used.contains(cue.id));
            if (track!=3) {cue.y=.24;cue.fontSize=40;cue.textColor="#ffda89";}
            patch(cue,a);
            written<<int(p.clips.size());
            p.clips.append(cue);
        }
    }
    return changed(p,written);
}
Json exportText(Context &ctx,const Json &a) {
    const auto track=a["track"].toString("T1");
    const int index=track=="all"?-1:textTrack(ctx.p,a,"T1",false);
    const auto count=ctx.p.subtitleRows(index).size();
    const bool deferred=pendingCues(ctx,index);
    require(count>0 || deferred,"所选轨道没有可导出的字幕");
    const auto output=absolute(a["output"].toString());
    require(QStringList{"srt","ass","vtt","lrc","txt"}.contains(QFileInfo(output).suffix().toLower()),"不支持的字幕扩展名");
    const auto file=ctx.stage(output);
    if (deferred) return {{"output",output},{"track",track},{"deferred",true}};
    QString error;
    if (!ctx.dry && !writeSubtitles(file,ctx.p,error,index)) fail("SUBTITLE_WRITE_FAILED",error);
    return {{"output",output},{"count",count},{"track",track}};
}
} // namespace

void registerEffects(Registry &r) {
    const Params targets={{"id","string"},{"ids","array"}};
    const QString preset="enum(plain|warm|cool|mono|film)";
    const QString motion="enum(in|out|pan|fade|clear)";
    auto all=options(Position|Crop|Color|Effects|Text|Sound|Transition,targets);
    all.insert("preset",preset);
    all.insert("motion",motion);
    all.insert("caption","string");
    r.add("clip.update","用 id 或 ids 数组修改属性。caption 设置片段字幕。颜色使用 #RRGGBB 或 #AARRGGBB。",all,update);
    auto geometry=options(Position|Crop,targets);
    geometry.insert("motion",motion);
    r.add("clip.transform","指定 id 或 ids。中心为 (0,0)，x、y 分别相对画布宽高。裁切用比例。motion 重建运动关键帧。",geometry,update);
    auto color=options(Color,targets);
    color.insert("preset",preset);
    r.add("clip.color","指定 id 或 ids。先应用预设，再覆盖单项。lut 指本地 .cube 文件，none 清除。",color,update);
    r.add("clip.effect","指定 id 或 ids。chroma 用 #RRGGBB 或 none。region 开启局部区域，X/Y 为中心，W/H 为宽高，均为比例。polygon 为 3 至 128 个 [x,y]，tracking 为 2 至 256 个 [源毫秒,x,y]。传空数组清除路径。",options(Effects,targets),update);
    r.add("clip.audio","指定 id 或 ids。volume 以 1 为原音量，EQ 为 dB，pitch 为半音。audioStream 从 0 开始。duck 在 A2 发声时降低本片段音量。",options(Sound,targets),update);
    r.add("clip.transition","在指定 id 的片段开头设置转场，duration 为毫秒，初始 500。cross 需要前一段保留素材余量。",
          {{"id","string!"},{"type",all.value("transition")+"!"},{"duration","int[1,60000]"}},update);
    r.add("clip.copyAttributes","将 source 属性复制到 id 或 ids。groups 是 transform、crop、color、effects、audio、transition、keys、text、speed 的子集。关键帧按时长缩放，保留目标文字。",
          {{"id","string"},{"ids","array"},{"source","string!"},{"groups","array!"}},copyAttributes);
    r.add("clip.follow","叠加层或文字 id 跟随主轨视频 source。tracking 用 2 至 256 个 [源毫秒,x,y] 比例坐标，默认沿用源路径。",
          {{"id","string!"},{"source","string!"},{"tracking","array"}},follow);
    r.add("audio.crossfade","移动后段 to，使其与前段 from 交叉淡化 duration 毫秒。需要两个独立音频片段。",
          {{"from","string!"},{"to","string!"},{"duration","int[1,60000]!"}},crossfade);
    const Params key={{"id","string!"},{"time","int[0,2419200000]!"}};
    auto values=options(Position,key);
    values.insert("volume","number[0,4]");
    values.insert("easing","enum(linear|in|out|inout|bounce|hold|cubic)");
    values.insert("y1","number[-1,2]");
    values.insert("y2","number[-1,2]");
    r.add("keyframe.set","在片段内 time 毫秒写入或更新关键帧。未指定属性按原曲线取值。easing 是进入该帧的曲线，cubic 可设 y1、y2。",values,keyframe);
    r.add("keyframe.remove","删除片段内 time 毫秒处的关键帧。",key,keyframe);
    r.add("keyframe.clear","清除该片段全部关键帧。",{{"id","string!"}},keyframe);
    const Params layer={{"id","string"},{"track","string"},{"start","int[0,315360000000]"},
                        {"end","int[1,315964800000]"},{"duration","int[1,604800000]"}};
    auto text=options(Position|Text,layer);
    text.insert("text","string!");
    r.add("subtitle.add","在文字轨添加字幕。默认 T1，start 默认 0，指定 end 或 duration，默认 3000 毫秒。",text,addLayer);
    r.add("title.add","在文字轨添加标题。默认 T2，start 默认 0，指定 end 或 duration，默认 3000 毫秒。",text,addLayer);
    auto shape=options(Position,layer);
    shape.insert("type","enum(arrow|circle|rect|line|highlight)!");
    shape.insert("textColor","string");
    shape.insert("stroke","int[1,40]");
    r.add("shape.add","添加图形，默认 T2，时长默认 3000 毫秒。textColor 指定颜色。",shape,addLayer);
    auto adjustment=options(Color,layer);
    for (auto key:{"opacity","blur","sharpen","mosaic","vignette"}) adjustment.insert(key,all.value(key));
    adjustment.insert("preset",preset);
    r.add("adjustment.add","在文字轨添加调整图层，默认 T2，时长默认 3000 毫秒。opacity 控制调色强度。",adjustment,addLayer);
    text.remove("track");
    text["id"]="string!";
    text["text"]="string";
    r.add("subtitle.update","校对单条字幕或标题的时间、文字或样式。只改 start 时保留时长。",text,editSubtitle);
    auto style=options(Text|Position,targets);
    style.insert("track","string");
    r.add("subtitle.style","按 id、ids 数组或整条 track 批量修改样式与位置。",style,editSubtitle);
    r.add("subtitle.replace","在文字轨按大小写精确替换，默认 T1。replace 省略时删除匹配字串，不能清空整条字幕。",
          {{"track","string"},{"find","string!"},{"replace","string"}},replaceText);
    r.add("subtitle.split","按 UTF-16 索引 index 断句，或按 limit 字及标点断句，默认 22。",
          {{"id","string!"},{"index","int[1,16383]"},{"limit","int[1,16384]"}},splitText);
    r.add("subtitle.merge","合并同轨下一条字幕，沿用首条样式，默认换行连接。",
          {{"id","string!"},{"separator","string"}},mergeText);
    const Params input={{"file","string!"},{"track","string"},{"offset","int[-315360000000,315360000000]"}};
    r.add("subtitle.import","导入 UTF-8 的 SRT、ASS、SSA、VTT、LRC 或 TXT，默认 T1。可将译文导入另一文字轨，offset 为时间偏移毫秒。",options(Text|Position,input),readText);
    r.add("subtitle.bilingual","将译文按时间重叠匹配并追加到原文下方，默认 T1。offset 为时间偏移毫秒。",input,readText);
    r.add("subtitle.export","按扩展名写入 SRT、ASS、VTT、LRC 或 TXT。track 默认为 T1，all 导出全部可见文字。",
          {{"output","string!"},{"track","string"}},exportText,false);
}
} // namespace cli
