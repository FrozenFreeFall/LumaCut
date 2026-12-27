#include "Types.h"
#include "CaptionLayout.h"

#include <QDir>
#include <QDataStream>
#include <QSet>
#include <QDateTime>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QSaveFile>
#include <QThread>
#include <QPainterPath>
#include <QRegularExpression>
#include <algorithm>
#include <utility>
#include <type_traits>

int Project::addTrack(int kind,const QString &name) {
    if (tracks.size()>=maxTracks || name.trimmed().isEmpty() || kind<0 || kind>2) return -1;
    Track lane{name.trimmed().left(80),false,false,false,kind==1?42:56,int(tracks.size()),kind};
    tracks.append(lane);
    return int(tracks.size())-1;
}
bool Project::removeTrack(int i) {
    if (i<9 || i>=tracks.size() || tracks[i].locked) return false;
    for (const auto &c : std::as_const(clips)) if (c.track==i) return false;
    const int z=tracks[i].order;
    tracks.removeAt(i);
    for (auto &t : tracks) if (t.order>z) --t.order;
    for (auto &c : clips) if (c.track>i) --c.track;
    return true;
}
qint64 Project::minimumSourceMs(const Clip &clip) const {
    if (clip.isText()) return 1;
    // Round down so successive frames at fractional millisecond boundaries remain editable.
    return qMin(clip.media.durationMs,qMax<qint64>(1,qint64(1000./qMax(1,fps)*clip.speed)));
}
int Project::mediaIndex(const QString &path) const {
    for (int i = 0; i < library.size(); ++i)
        if (library[i].path.compare(path, Qt::CaseInsensitive) == 0) return i;
    return -1;
}

qint64 Project::startOf(int index) const {
    if (index >= 0 && index < clips.size() && clips[index].track) return clips[index].startMs;
    qint64 t=0;
    for (int i=0; i<index && i<clips.size(); ++i)
        if (!clips[i].track) t+=clips[i].duration();
    return t;
}
qint64 Project::mainDuration() const { return startOf(int(clips.size())); }
qint64 Project::duration() const {
    qint64 main=0, last=0;
    for (const auto &c : clips) {
        if (c.track) last=qMax(last,c.startMs+c.duration());
        else main+=c.duration();
    }
    return qMax(main,last);
}
int Project::indexAt(qint64 ms) const {
    int last=-1;
    for (int i=0;i<clips.size();++i) if (!clips[i].track) {
        last=i;
        ms-=clips[i].duration();
        if (ms<0) return i;
    }
    return ms==0 ? last : -1;
}
bool Project::complex() const {
    for (const auto &track:tracks) if (!track.fx.isEmpty()) return true;
    if (blurBackground || background!="#000000" || tracks[0].muted || tracks[0].hidden) return true;
    for (const auto &c : clips)
        if (c.track || !c.fx.isEmpty() || c.media.kind!=MediaKind::Video || c.freeze || c.reverse || c.volume>1 ||
            c.scale!=1 || c.x || c.y || c.rotation || c.opacity!=1 || c.flipH || c.flipV ||
            c.cropLeft || c.cropRight || c.cropTop || c.cropBottom || !c.keys.isEmpty() ||
            c.brightness || c.contrast!=1 || c.saturation!=1 || c.temperature || c.hue || c.exposure ||
            c.blur || c.sharpen || c.vignette || c.mosaic || c.denoise || c.normalize || c.duck ||
            !c.mask.isEmpty() || !c.chroma.isEmpty() || !c.lut.isEmpty() || !c.transition.isEmpty() ||
            c.fadeInMs || c.fadeOutMs || !c.animation.isEmpty()) return true;
    return false;
}

void Clip::setSpeed(double value) {
    if (value==speed || value<.25 || value>4) return;
    const double ratio=speed/value;
    speed=value;
    fx.remove("glyphMs");
    for (auto &k : keys) k.ms=qMin(duration(),qRound64(k.ms*ratio));
    const auto last=std::unique(keys.begin(),keys.end(),[](const auto &a,const auto &b){return a.ms==b.ms;});
    keys.erase(last,keys.end());
}

Keyframe Clip::at(qint64 t) const {
    t=qMax<qint64>(0,t);
    Keyframe a{0,x,y,scale,rotation,opacity,volume};
    for (const auto &b : keys) {
        if (b.ms<=t) { a=b; continue; }
        double f=qBound(0.,(t-a.ms)/double(b.ms-a.ms),1.);
        if (b.easing=="in") f*=f;
        else if (b.easing=="out") f=1-(1-f)*(1-f);
        else if (b.easing=="inout") f=f*f*(3-2*f);
        else if (b.easing=="hold") f=0;
        else if (b.easing=="bounce") f=qBound(0.,f+2*f*(1-f)*(2*f-.6),1.);
        else if (b.easing.startsWith("cubic:")) {
            const double y1=qBound(-1.,b.easing.section(':',1,1).toDouble(),2.);
            const double y2=qBound(-1.,b.easing.section(':',2,2).toDouble(),2.);
            f=qBound(0.,3*(1-f)*(1-f)*f*y1+3*(1-f)*f*f*y2+f*f*f,1.);
        }
        auto mix=[f](double v,double w){ return v+(w-v)*f; };
        return {t,mix(a.x,b.x),mix(a.y,b.y),mix(a.scale,b.scale),mix(a.rotation,b.rotation),
                mix(a.opacity,b.opacity),mix(a.volume,b.volume),b.easing};
    }
    a.ms=t;
    return a;
}

bool Project::split(qint64 positionMs, int index) {
    if (index<0) index=indexAt(positionMs);
    if (index<0 || index>=clips.size()) return false;
    const auto old=clips.at(index);
    const auto offset=positionMs-startOf(index);
    if (tracks[old.track].locked || offset<=0 || offset>=old.duration()) return false;
    const auto length=qRound64(offset*old.speed);
    const auto cut=old.reverse ? old.outMs-length : old.inMs+length;
    const auto minimum=minimumSourceMs(old);
    if (cut-old.inMs<minimum || old.outMs-cut<minimum) return false;
    clips.insert(index+1, old);
    clips[index+1].id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    trim(index,old.reverse?cut:old.inMs,old.reverse?old.outMs:cut);
    trim(index+1,old.reverse?old.inMs:cut,old.reverse?cut:old.outMs);
    if (old.freeze) {
        clips[index+1].outMs=old.inMs+(old.outMs-cut);
        clips[index+1].inMs=old.inMs;
    }
    if (old.track) clips[index+1].startMs=positionMs;
    clips[index+1].transition.clear();
    clips[index].fadeOutMs=clips[index+1].fadeInMs=0;
    return true;
}

bool Project::trim(int index,qint64 inMs,qint64 outMs) {
    if (index<0 || index>=clips.size()) return false;
    auto &c=clips[index];
    const bool still=c.isText() || c.isImage() || c.freeze;
    if (tracks[c.track].locked || inMs<0 || outMs>(still?604800000LL:c.media.durationMs) ||
        outMs-inMs<minimumSourceMs(c) || (inMs==c.inMs && outMs==c.outMs)) return false;
    const qint64 shift=qRound64((c.reverse ? c.outMs-outMs : inMs-c.inMs)/c.speed);
    if (!c.keys.isEmpty()) {
        const auto end=shift+qRound64((outMs-inMs)/c.speed);
        auto first=c.at(shift),last=c.at(end);
        first.ms=0;
        last.ms=end-shift;
        QVector<Keyframe> keys;
        if (shift!=0 || c.keys.first().ms==0) keys.append(first);
        for (auto k : std::as_const(c.keys))
            if (k.ms>shift && k.ms<end) { k.ms-=shift; keys.append(k); }
        if (end<=c.keys.last().ms) keys.append(last);
        c.keys=keys;
    }
    if (c.freeze) { outMs=c.inMs+outMs-inMs; inMs=c.inMs; }
    c.fx.remove("glyphMs");
    c.inMs=inMs;
    c.outMs=outMs;
    return true;
}

// Version 2 stores only non-default effects. One member list serves both directions.
namespace {
template<class F> void fields(Clip &c,F visit) {
    static const Clip defaults;
    visit("group",c.groupId,defaults.groupId);
    visit("link",c.linkId,defaults.linkId);
    visit("compound",c.compoundId,defaults.compoundId);
    visit("track", c.track, defaults.track);
    visit("startMs", c.startMs, defaults.startMs);
    visit("x", c.x, defaults.x);
    visit("y", c.y, defaults.y);
    visit("scale", c.scale, defaults.scale);
    visit("rotation", c.rotation, defaults.rotation);
    visit("opacity", c.opacity, defaults.opacity);
    visit("cropLeft", c.cropLeft, defaults.cropLeft);
    visit("cropRight", c.cropRight, defaults.cropRight);
    visit("cropTop", c.cropTop, defaults.cropTop);
    visit("cropBottom", c.cropBottom, defaults.cropBottom);
    visit("flipH", c.flipH, defaults.flipH);
    visit("flipV", c.flipV, defaults.flipV);
    visit("reverse", c.reverse, defaults.reverse);
    visit("brightness", c.brightness, defaults.brightness);
    visit("contrast", c.contrast, defaults.contrast);
    visit("saturation", c.saturation, defaults.saturation);
    visit("temperature", c.temperature, defaults.temperature);
    visit("hue", c.hue, defaults.hue);
    visit("exposure", c.exposure, defaults.exposure);
    visit("blur", c.blur, defaults.blur);
    visit("sharpen", c.sharpen, defaults.sharpen);
    visit("vignette", c.vignette, defaults.vignette);
    visit("mosaic", c.mosaic, defaults.mosaic);
    visit("mask", c.mask, defaults.mask);
    visit("lutStrength", c.lutStrength, defaults.lutStrength);
    visit("feather", c.feather, defaults.feather);
    visit("chroma", c.chroma, defaults.chroma);
    visit("similarity", c.similarity, defaults.similarity);
    visit("transition", c.transition, defaults.transition);
    visit("transitionMs", c.transitionMs, defaults.transitionMs);
    visit("fadeInMs", c.fadeInMs, defaults.fadeInMs);
    visit("fadeOutMs", c.fadeOutMs, defaults.fadeOutMs);
    visit("denoise", c.denoise, defaults.denoise);
    visit("normalize", c.normalize, defaults.normalize);
    visit("duck", c.duck, defaults.duck);
    visit("font", c.font, defaults.font);
    visit("textColor", c.textColor, defaults.textColor);
    visit("outlineColor", c.outlineColor, defaults.outlineColor);
    visit("textBackground", c.textBackground, defaults.textBackground);
    visit("fontSize", c.fontSize, defaults.fontSize);
    visit("outline", c.outline, defaults.outline);
    visit("shadow", c.shadow, defaults.shadow);
    visit("highlight", c.highlight, defaults.highlight);
    visit("animation", c.animation, defaults.animation);
    visit("freeze", c.freeze, defaults.freeze);
}
bool validStyle(const Clip &c, const Project &p) {
    auto between=[](double value,double min,double max){return value>=min && value<=max;};
    const bool still=c.freeze || c.isText() || c.isImage();
    if (c.inMs<0 || c.outMs>(still?604800000LL:c.media.durationMs) ||
        (c.freeze && (c.inMs>=c.media.durationMs || c.isText() || c.isImage() || c.isAudio() || c.reverse)) ||
        c.outMs<=c.inMs ||
        !between(c.speed,.25,4) || !between(c.volume,0,4) ||
        c.caption.size()>(c.isText()?16384:100)) return false;
    if (c.cropLeft<0 || c.cropTop<0 || c.cropRight<0 || c.cropBottom<0 ||
        c.cropLeft+c.cropRight>0.98 || c.cropTop+c.cropBottom>0.98 ||
        c.startMs<0 || c.startMs>315360000000LL || c.track<0 || c.track>=p.tracks.size() ||
        c.isText()!=(p.trackKind(c.track)==1) || c.isAudio()!=(p.trackKind(c.track)==2) || (c.isAudio() && !c.media.hasAudio) ||
        (c.media.kind==MediaKind::Audio && !c.isAudio()) ||
        !between(c.scale,0.01,10) || !between(c.opacity,0,1) || qAbs(c.x)>5 || qAbs(c.y)>5 ||
        qAbs(c.rotation)>3600 || c.fontSize<0 || c.fontSize>500 || c.outline<0 || c.outline>40 ||
        !between(c.brightness,-1,1) || !between(c.contrast,0,4) || !between(c.saturation,0,4) ||
        !between(c.temperature,-1,1) || !between(c.hue,-360,360) || !between(c.exposure,-3,3) ||
        !between(c.blur,0,100) || !between(c.sharpen,0,5) || !between(c.vignette,0,1) ||
        !between(c.mosaic,0,200) || !between(c.feather,0,1) || !between(c.similarity,0,1) ||
        !between(c.lutStrength,0,1) || c.keys.size()>1024 || c.transitionMs<0 ||
        c.transitionMs>60000 || c.fadeInMs<0 || c.fadeOutMs<0 ||
        (!c.chroma.isEmpty() && !QRegularExpression("^#[0-9a-fA-F]{6}$").match(c.chroma).hasMatch()) ||
        !QColor(c.textColor).isValid() || !QColor(c.outlineColor).isValid() || !QColor(c.textBackground).isValid()) return false;
    qint64 prev=-1;
    for (const auto &k : c.keys) {
        if (k.ms<=prev || k.ms>2419200000LL || qAbs(k.x)>5 || qAbs(k.y)>5 ||
            !between(k.scale,.01,10) || qAbs(k.rotation)>3600 ||
            !between(k.opacity,0,1) || !between(k.volume,0,4)) return false;
        prev=k.ms;
    }
    return true;
}
}
// Only content contributing to this interval affects its preview. Include
// neighbouring frames at cuts for dissolves, and file revisions for relinks.
QByteArray Project::previewKey(qint64 from,qint64 until) const {
    QByteArray data;
    QDataStream out(&data,QIODevice::WriteOnly);
    out << std::any_of(tracks.cbegin(),tracks.cend(),[](const Track &t){return t.fx.value("solo").toBool();});
    out << from << until << width << height << fps << background << blurBackground;
    qint64 main=0;
    QSet<QString> seen;
    auto file=[&](const QString &path){
        out<<path;
        if (path.isEmpty() || seen.contains(path)) return;
        seen.insert(path);
        const QFileInfo info(path);
        out<<info.size()<<info.lastModified().toMSecsSinceEpoch();
    };
    for (int i=0;i<clips.size();++i) {
        const auto &clip=clips.at(i);
        const auto start=clip.track?clip.startMs:main;
        auto end=start+clip.duration();
        if (!clip.track) {
            main=end;
            if (end<=from && from-end<=60000) {
                for (int j=i+1;j<clips.size();++j) if (!clips.at(j).track) {
                    const auto &next=clips.at(j);
                    if (!next.transition.isEmpty()) end+=qMin<qint64>(next.duration(),next.transitionMs);
                    break;
                }
            }
        }
        if (end<=from || start>=until) continue;
        auto c=clip;
        const auto &t=tracks.at(c.track);
        out<<start<<t.hidden<<t.muted<<t.order<<t.fx<<c.fx<<c.inMs<<c.outMs<<c.speed<<c.volume
           <<c.caption<<int(c.media.kind)<<c.media.hasAudio<<c.media.width<<c.media.height<<c.media.durationMs;
        file(c.media.path);file(c.lut);
        fields(c,[&](const char*,const auto &v,const auto&){out<<v;});
        out<<qint32(c.keys.size());
        for (const auto &k:std::as_const(c.keys)) out<<k.ms<<k.x<<k.y<<k.scale<<k.rotation<<k.opacity<<k.volume<<k.easing;
    }
    return QCryptographicHash::hash(data,QCryptographicHash::Sha256);
}
QByteArray Project::serialize(const QString &fileName,QString &error) const {
    error.clear();
    const QDir root=QFileInfo(fileName).absoluteDir();
    QJsonArray sources,edits,lanes,marks;
    QHash<QString,int> ids;
    for (const auto &m : library) {
        ids.insert(m.path,int(sources.size()));
        sources.append(QJsonObject{{"file",root.relativeFilePath(m.path)},{"duration",m.durationMs},
            {"w",m.width},{"h",m.height},{"audio",m.hasAudio},{"kind",int(m.kind)},{"audioStreams",m.audioStreams},
            {"folder",m.folder},{"tags",m.tags},{"favorite",m.favorite},{"id",m.id},{"estimated",m.estimated}});
    }
    for (auto c : clips) {
        if ((!c.isText() && !ids.contains(c.media.path)) || !validStyle(c,*this)) {
            error="素材缺失或片段属性超出范围。"; return {};
        }
        QJsonObject o{{"source",c.isText()?-1:ids.value(c.media.path)},{"in",c.inMs},{"out",c.outMs},
                      {"speed",c.speed},{"volume",c.volume},{"caption",c.caption}};
        fields(c,[&](const char *key,const auto &v,const auto &initial){if (v!=initial) o[key]=v;});
        o["id"]=c.id;
        if (!c.fx.isEmpty()) o["fx"]=QJsonObject::fromVariantMap(c.fx);
        if (!c.lut.isEmpty()) o["lut"]=root.relativeFilePath(c.lut);
        QJsonArray keys;
        for (const auto &k : std::as_const(c.keys)) keys.append(QJsonArray{k.ms,k.x,k.y,k.scale,k.rotation,k.opacity,k.volume,k.easing});
        if (!keys.isEmpty()) o["keys"]=keys;
        edits.append(o);
    }
    for (const auto &t : tracks) lanes.append(QJsonObject{{"name",t.name},{"locked",t.locked},
        {"hidden",t.hidden},{"muted",t.muted},{"height",t.height},{"order",t.order},{"kind",t.kind},
        {"ripple",t.ripple},{"fx",QJsonObject::fromVariantMap(t.fx)}});
    for (auto t : markers) marks.append(t);
    const bool multi=!sequences.isEmpty() || activeSequence!="主序列";
    QJsonObject doc{{"format","LumaCut"},{"version",multi?4:3},{"ripple",ripple},
        {"width",width},{"height",height},{"fps",fps},{"library",sources},{"clips",edits},
        {"tracks",lanes},{"markers",marks},{"rangeIn",rangeIn},{"rangeOut",rangeOut},{"loop",loop},
        {"background",background},{"blurBackground",blurBackground}};
    if(multi) {
        if(activeSequence.trimmed().isEmpty() || activeSequence.size()>80 || sequences.contains(activeSequence) || sequences.size()>63) {
            error="序列名或序列数量超出范围。";return {};
        }
        doc["activeSequence"]=activeSequence;
        QJsonObject other;
        qint64 used=0;
        for(auto i=sequences.cbegin();i!=sequences.cend();++i) {
            if(!i.value() || !i.value()->sequences.isEmpty() || i.key().trimmed().isEmpty() || i.key().size()>80) {
                error="序列快照无效。";return {};
            }
            const auto body=i.value()->serialize(fileName,error);
            if(body.isEmpty()) return {};
            used+=body.size();
            if(used>64*1024*1024) {error="序列总大小超过 64 MB。";return {};}
            other[i.key()]=QJsonDocument::fromJson(body).object();
        }
        doc["sequences"]=other;
    }
    const QByteArray bytes=QJsonDocument(doc).toJson(QJsonDocument::Compact);
    if (bytes.size()>64*1024*1024) {error="工程超过 64 MB，请拆分工程。";return {};}
    return bytes;
}

bool Project::save(const QString &fileName,QString &error) const {
    const QByteArray bytes=serialize(fileName,error);
    if (bytes.isEmpty()) return false;
    // A recently read target can briefly be locked against replacement on
    // Windows. Retry the entire atomic save, never truncate the target.
    for (unsigned long delay : {0UL, 15UL, 35UL, 70UL}) {
        if (delay) QThread::msleep(delay);
        QSaveFile file(fileName);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
            error = file.errorString();
            return false;
        }
        if (file.commit()) {
            error.clear();
            return true;
        }
        error = file.errorString();
        if (file.error() != QFileDevice::RenameError && file.error() != QFileDevice::PermissionsError)
            break;
    }
    return false;
}

bool Project::load(const QString &fileName, QString &error) {
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    error = QStringLiteral("工程损坏、格式不兼容或包含无效参数。");
    if (file.size() > 64 * 1024 * 1024) return false;
    return deserialize(fileName,file.readAll(),error);
}

bool Project::deserialize(const QString &fileName,const QByteArray &bytes,QString &error) {
    error = QStringLiteral("工程损坏、格式不兼容或包含无效参数。");
    if (bytes.size()>64*1024*1024) return false;
    const QJsonObject obj = QJsonDocument::fromJson(bytes).object();
    if (obj["format"].toString() != "LumaCut" || (obj["version"].toInt()<1 || obj["version"].toInt()>4) ||
        !obj["library"].isArray() || !obj["clips"].isArray()) return false;
    Project next;
    if(obj["version"].toInt()==4) {
        next.activeSequence=obj["activeSequence"].toString();
        const auto other=obj["sequences"].toObject();
        if(!obj["sequences"].isObject() || next.activeSequence.trimmed().isEmpty() || next.activeSequence.size()>80 ||
           other.contains(next.activeSequence) || other.size()>63) return false;
        for(auto it=other.begin();it!=other.end();++it) {
            const auto sub=it.value().toObject();
            if(sub["version"].toInt()!=3 || sub.contains("sequences") || it.key().trimmed().isEmpty() || it.key().size()>80) return false;
            auto child=std::make_shared<Project>();
            QString detail;
            if(!child->deserialize(fileName,QJsonDocument(sub).toJson(QJsonDocument::Compact),detail)) return false;
            next.sequences.insert(it.key(),child);
        }
    }
    next.width = obj["width"].toInt();
    next.height = obj["height"].toInt();
    next.fps = obj["fps"].toInt();
    if (next.width < 64 || next.width > 4096 || next.width % 2 ||
        next.height < 64 || next.height > 4096 || next.height % 2 ||
        next.fps < 1 || next.fps > 60) return false;
    const QDir root = QFileInfo(fileName).absoluteDir();
    if (obj["version"].toInt()>=2) {
        const auto lanes=obj["tracks"].toArray();
        if (lanes.size()<next.tracks.size() || lanes.size()>maxTracks) return false;
        next.tracks.resize(lanes.size());
        next.ripple=obj["ripple"].toBool();
        for (int i=0;i<lanes.size();++i) {
            const auto t=lanes[i].toObject();
            auto &track=next.tracks[i];
            track={t["name"].toString(),t["locked"].toBool(),t["hidden"].toBool(),
                   t["muted"].toBool(),t["height"].toInt(),t["order"].toInt()};
            track.kind=t["kind"].toInt();
            track.ripple=t["ripple"].toBool(true);
            track.fx=t["fx"].toObject().toVariantMap();
            if (track.kind<0 || track.kind>2 || track.height<16 || track.height>600 || track.order<0 || track.order>=lanes.size()) return false;
        }
        next.background=obj["background"].toString();
        if (!QRegularExpression("^#[0-9a-fA-F]{6}$").match(next.background).hasMatch()) return false;
        next.blurBackground=obj["blurBackground"].toBool();
        next.loop=obj["loop"].toBool();
        next.rangeIn=obj["rangeIn"].toInteger();
        next.rangeOut=obj["rangeOut"].toInteger();
        if (next.rangeIn<0 || next.rangeOut<0) return false;
        for (auto v : obj["markers"].toArray()) if (v.toInteger(-1)>=0) next.markers.append(v.toInteger());
    }
    QSet<QString> paths,clipIds;
    for (const auto &item : obj["library"].toArray()) {
        const auto s=item.toObject();
        const auto path=s["file"].toString();
        Media m{QDir::cleanPath(root.absoluteFilePath(path)),s["duration"].toInteger(),s["w"].toInt(),
                s["h"].toInt(),s["audio"].toBool(),MediaKind(s["kind"].toInt())};
        m.audioStreams=s["audioStreams"].toInt(m.hasAudio?1:0);
        m.folder=s["folder"].toString(); m.tags=s["tags"].toString(); m.favorite=s["favorite"].toBool();
        m.id=s["id"].toString();m.estimated=s["estimated"].toBool();
        if (path.isEmpty() || path.contains(QChar::Null) || m.kind==MediaKind::Text ||
            int(m.kind)<0 || int(m.kind)>int(MediaKind::Gif) || m.durationMs<=0 ||
            m.durationMs>604800000 || paths.contains(m.path.toCaseFolded()) || m.audioStreams<0 || m.audioStreams>1024 ||
            (m.kind==MediaKind::Audio ? !m.hasAudio : m.width<=0 || m.height<=0)) return false;
        paths.insert(m.path.toCaseFolded());
        next.library.append(m);
    }
    for (const auto &item : obj["clips"].toArray()) {
        const auto s=item.toObject();
        const int source=s["source"].toInt(-2);
        if (source < -1 || source>=next.library.size()) return false;
        Clip c;
        c.media=source<0 ? Media{"",604800000,0,0,false,MediaKind::Text} : next.library.at(source);
        c.inMs=s["in"].toInteger(-1);
        c.outMs=s["out"].toInteger(-1);
        c.speed=s["speed"].toDouble(-1);
        c.volume=s["volume"].toDouble(-1);
        c.caption=s["caption"].toString();
        bool ok=true;
        fields(c,[&](const char *key,auto &v,const auto &initial){
            if (!s.contains(key)) return;
            const QJsonValue value=s[key];
            if (value.type()!=QJsonValue(initial).type()) ok=false;
            using T=std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T,bool>) v=value.toBool();
            else if constexpr (std::is_same_v<T,QString>) v=value.toString();
            else if constexpr (std::is_same_v<T,double>) v=value.toDouble();
            else if constexpr (std::is_same_v<T,int>) v=value.toInt();
            else v=value.toInteger();
        });
        c.audioLane=next.trackKind(c.track)==2;
        c.fx=s["fx"].toObject().toVariantMap();
        const auto id=s["id"].toString();
        if (!id.isEmpty() && !clipIds.contains(id)) c.id=id;
        clipIds.insert(c.id);
        if (!ok) return false;
        if (!s["lut"].toString().isEmpty()) c.lut=QDir::cleanPath(root.absoluteFilePath(s["lut"].toString()));
        for (auto data : s["keys"].toArray()) {
            const auto a=data.toArray();
            if (a.size()!=7 && a.size()!=8) return false;
            c.keys.append(Keyframe{a[0].toInteger(-1),a[1].toDouble(),a[2].toDouble(),a[3].toDouble(),
                a[4].toDouble(),a[5].toDouble(),a[6].toDouble(),a.size()==8?a[7].toString():QString{}});
        }
        if (!validStyle(c,next)) return false;
        next.clips.append(c);
    }
    *this=std::move(next);
    error.clear();
    return true;
}

QString timeCode(qint64 ms) {
    ms = qMax<qint64>(0, ms);
    return QStringLiteral("%1:%2:%3.%4")
        .arg(ms / 3600000, 2, 10, QChar('0')).arg(ms / 60000 % 60, 2, 10, QChar('0'))
        .arg(ms / 1000 % 60, 2, 10, QChar('0')).arg(ms % 1000, 3, 10, QChar('0'));
}

QImage captionImage(const QString &caption,QSize size) {
    Clip c;
    c.caption=caption;
    return captionImage(c,size);
}
QImage captionImage(const Clip &c,QSize size) {
    if (c.caption.trimmed().isEmpty() || size.isEmpty()) return {};
    QImage image(size,QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHints(QPainter::Antialiasing|QPainter::TextAntialiasing);
    const double unit=qMin(size.width(),size.height())/1080.;
    const int shape=c.fx.value("shape").toInt();
    if (shape>0) {
        const double w=qMin(size.width(),size.height())*.38, h=w*.66;
        const QColor color(c.textColor);
        const double stroke=qMax(1.,unit*qBound(1,c.fx.value("stroke",8).toInt(),40));
        p.translate(size.width()/2.,size.height()/2.);
        p.setPen(QPen(color,stroke,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        if (shape==1 || shape==4) {
            p.drawLine(QPointF(-w/2,0),QPointF(w/2,0));
            if (shape==1) p.drawPolyline(QPolygonF{{w*.32,-w*.14},{w*.5,0},{w*.32,w*.14}});
        } else if (shape==2) p.drawEllipse(QPointF(),w*.42,w*.42);
        else {
            if (shape==5) {QColor tint=color;tint.setAlpha(85);p.setBrush(tint);}
            p.drawRoundedRect(QRectF(-w/2,-h/2,w,h),unit*6,unit*6);
        }
        p.end();
        return image;
    }
    const QFont font=captionFont(c,size);
    const int px=font.pixelSize();
    QFontMetricsF fm(font);
    const auto lines=captionLines(c.caption,fm,size.width());
    const double h=lines.size()*fm.lineSpacing();
    double y=(c.isText()?(size.height()-h)*.5:size.height()*.902-h)+fm.ascent();
    QPainterPath glyphs;
    for (const auto &line : std::as_const(lines)) {
        glyphs.addText((size.width()-fm.horizontalAdvance(line))*.5,y,font,line);
        y+=fm.lineSpacing();
    }
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(c.textBackground));
    p.drawRoundedRect(glyphs.boundingRect().adjusted(-px*.5,-px*.24,px*.5,px*.24),px*.16,px*.16);
    if (c.shadow) p.fillPath(glyphs.translated(px*.06,px*.08),QColor(0,0,0,170));
    if (c.outline>0) p.strokePath(glyphs,QPen(QColor(c.outlineColor),unit*c.outline*2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    p.fillPath(glyphs,QColor(c.textColor));
    return image;
}

bool readSrt(const QString &path,QVector<Clip> &items,QString &error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { error=f.errorString();return false; }
    if (f.size()>16*1024*1024) {error="字幕文件超过 16 MB";return false;}
    auto text=QString::fromUtf8(f.readAll()).replace("\r\n","\n").replace('\r','\n').trimmed();
    const QRegularExpression time(R"((\d{1,4}):([0-5]\d):([0-5]\d)[,.](\d{3})\s*-->\s*(\d{1,4}):([0-5]\d):([0-5]\d)[,.](\d{3}))");
    QVector<Clip> result;
    for (const auto &block : text.split(QRegularExpression("\\n[ \\t]*\\n+"),Qt::SkipEmptyParts)) {
        auto lines=block.split('\n');
        if (!lines.first().contains("-->")) lines.removeFirst();
        auto m=time.match(lines.value(0));
        auto t=[&](int i){return ((m.captured(i).toLongLong()*60+m.captured(i+1).toInt())*60+m.captured(i+2).toInt())*1000+m.captured(i+3).toInt();};
        Clip c;
        c.media={"",604800000,0,0,false,MediaKind::Text};
        c.track=3;
        c.y=.34;
        c.startMs=t(1);
        c.outMs=t(5)-c.startMs;
        c.caption=lines.mid(1).join('\n').trimmed();
        if (!m.hasMatch() || c.outMs<=0 || c.outMs>604800000 || c.caption.isEmpty() || c.caption.size()>16384) {
            error=QString("第 %1 条字幕的时间或内容无效").arg(result.size()+1);return false;
        }
        result.append(c);
    }
    if (result.isEmpty()) {error="未找到字幕";return false;}
    items=result;
    error.clear();
    return true;
}
QVector<QPair<qint64,int>> Project::subtitleRows(int track) const {
    QVector<QPair<qint64,int>> cues;
    qint64 main=0;
    for (int i=0;i<clips.size();++i) {
        const auto &c=clips.at(i);
        const bool selected=track<0 ? !tracks.at(c.track).hidden : c.track==track;
        if (selected && !c.isAudio() && !c.caption.trimmed().isEmpty() &&
            !c.fx.value("adjustment").toBool() && !c.fx.contains("shape"))
            cues.append({c.track?c.startMs:main,i});
        if (!c.track) main+=c.duration();
    }
    std::sort(cues.begin(),cues.end());
    return cues;
}
bool writeSrt(const QString &path,const Project &project,QString &error,int track) {
    const auto cues=project.subtitleRows(track);
    if (cues.isEmpty()) {error="没有可导出的字幕";return false;}
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {error=f.errorString();return false;}
    int n=0;
    for (auto cue : std::as_const(cues)) {
        const auto &c=project.clips[cue.second];
        const QString block=QString::number(++n)+"\r\n"+timeCode(cue.first).replace('.',',')+
            " --> "+timeCode(cue.first+c.duration()).replace('.',',')+"\r\n"+QString(c.caption).replace("\n","\r\n")+"\r\n\r\n";
        if (f.write(block.toUtf8())<0) {error=f.errorString();return false;}
    }
    if (!f.commit()) {error=f.errorString();return false;}
    error.clear();
    return true;
}
