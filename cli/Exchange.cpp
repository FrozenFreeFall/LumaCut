#include "Storage.h"
#include "MediaReader.h"
#include <QFileInfo>
#include <QRegularExpression>
#include <QUrl>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>

namespace cli {
namespace {
// Exchange formats carry cut decisions, not an editable LumaCut snapshot.
// All adapters use elapsed milliseconds internally. Convert to integer
// frames only at an EDL or FCPXML boundary.
constexpr qint64 limitMs=315360000000LL;
constexpr int maxEdits=10000;
void ensure(bool test,const QString &message) {
    if (!test) fail("INVALID_EXCHANGE",message);
}
struct Cut {
    QString path;
    qint64 at=0,in=0,length=0,available=0;
    bool audio=false;
};
struct Lane {
    QString name;
    bool audio=false;
    QVector<Cut> cuts;
};
struct Timeline {
    int fps=30,width=1920,height=1080;
    QVector<Lane> lanes;
    QStringList warnings;
    int count=0;
    void warn(const QString &msg) {
        if (!warnings.contains(msg) && warnings.size()<32) warnings.append(msg);
    }
    Lane &lane(QString name,bool audio=false) {
        ensure(lanes.size()<Project::maxTracks,"轨道数量超出限制");
        lanes.append(Lane{name.left(80),audio,{}});
        return lanes.last();
    }
    void append(Lane &lane,Cut cut) {
        ensure(++count<=maxEdits && cut.at>=0 && cut.in>=0 && cut.length>0 &&
               cut.at<=limitMs-cut.length && cut.in<=limitMs-cut.length && cut.available<=limitMs,
               "剪辑数量过多或剪辑时间无效");
        ensure(!cut.path.trimmed().isEmpty() && cut.path.size()<=4096 && !cut.path.contains(QChar::Null) &&
               !cut.path.contains('\r') && !cut.path.contains('\n'),"剪辑缺少有效的本地素材路径");
        lane.cuts.append(std::move(cut));
    }
    QJsonObject summary(const QString &name,const QString &path,qint64 duration) const {
        return {{name,path},{"clips",count},{"width",width},{"height",height},{"fps",fps},
                {"durationMs",duration},{"warnings",QJsonArray::fromStringList(warnings)}};
    }
};
qint64 milliseconds(double n) {
    ensure(std::isfinite(n) && std::abs(n)<=double(limitMs),"时间值无效或过长");
    return qRound64(n);
}
qint64 frames(qint64 ms,int fps) {return qRound64(ms*double(fps)/1000.);}
QString url(const QString &path) {return QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded);}
QString localMedia(QString path,const QDir &base) {
    const auto uri=QUrl(path);
    if (uri.isLocalFile()) {
        ensure(uri.host().isEmpty() && !uri.hasQuery() && !uri.hasFragment(),"仅支持本地素材，不接受共享路径");
        path=uri.toLocalFile();
    } else if (!QDir::isAbsolutePath(path)) ensure(uri.scheme().isEmpty(),"不支持远程素材链接");
    path=QDir::fromNativeSeparators(path);
    ensure(!path.isEmpty() && !path.startsWith("//") && !path.contains(QChar::Null),"不支持共享路径或空路径");
#ifdef Q_OS_WIN
    ensure(!path.mid(2).contains(':'),"不支持此素材路径");
#endif
    auto file=absolute(base.absoluteFilePath(path));
    workspacePath(file);
    return file;
}

Timeline collect(const Project &p,bool multi) {
    Timeline t;
    t.fps=p.fps;t.width=p.width;t.height=p.height;
    t.warn("仅交换当前序列的素材、轨道和剪辑区间。字幕、变换、特效、转场、混音、关键帧和轨道开关不会还原。");
    if (!multi) t.warn("此格式仅导出主轨，时间按工程帧率取整。");
    QVector<QVector<Cut>> tracks(p.tracks.size());
    qint64 next=0;
    for (const auto &c:p.clips) {
        if (c.track && !multi) continue;
        const auto at=c.track?c.startMs:next;
        if (!c.track) next+=c.duration();
        if (c.isText() || c.fx.value("adjustment").toBool() || c.media.path.isEmpty()) continue;
        auto duration=c.duration();
        if (c.reverse || c.freeze || c.speed!=1.) {
            t.warn("变速、定格和倒放按常速正放导出，源片段不足时保留空隙。");
            if (!c.isImage()) duration=qMin(duration,c.media.durationMs-c.inMs);
        }
        tracks[c.track].append(Cut{c.media.path,at,c.inMs,duration,qMax(c.media.durationMs,c.inMs+duration),c.media.hasAudio});
    }
    for (int i=0;i<tracks.size();++i) {
        auto &edits=tracks[i];
        if (edits.isEmpty()) continue;
        std::stable_sort(edits.begin(),edits.end(),[](const Cut &a,const Cut &b){return a.at<b.at;});
        const bool audio=p.trackKind(i)==2;
        t.lane(p.tracks[i].name,audio);
        for (const auto &cut:std::as_const(edits)) {
            const auto &cuts=t.lanes.last().cuts;
            if (!cuts.isEmpty() && cut.at<cuts.last().at+cuts.last().length) {
                t.warn("同轨重叠的片段已拆分至新轨道。");
                t.lane(p.tracks[i].name,audio);
            }
            t.append(t.lanes.last(),cut);
        }
    }
    ensure(t.count>0,"没有可交换的素材片段，请先添加主轨视频或图片");
    return t;
}

// CMX 3600, non-drop-frame straight cuts. Use a short reel ID and include
// file references as comments so names containing spaces round-trip.
QString timecode(qint64 n,int fps) {
    ensure(n>=0 && n<qint64(24*3600)*fps,"EDL 时间码必须在 24 小时内");
    auto number=[](qint64 v){return QString("%1").arg(v,2,10,QChar('0'));};
    return number(n/fps/3600)+":"+number(n/fps/60%60)+":"+number(n/fps%60)+":"+number(n%fps);
}
QByteArray edl(const Timeline &t) {
    QString s=QString("TITLE: LumaCut\r\nFCM: NON-DROP FRAME\r\n* LUMACUT FPS: %1\r\n\r\n").arg(t.fps);
    ensure(t.count<=999,"CMX 3600 最多支持 999 条事件");
    int id=0;
    for (const auto &cut:t.lanes.first().cuts) {
        const auto src=frames(cut.in,t.fps),start=frames(cut.at,t.fps),end=frames(cut.at+cut.length,t.fps);
        ensure(end>start,"片段不足一帧，不能写入 EDL");
        auto tc=[&](qint64 f){return timecode(f,t.fps);};
        const auto no=QString("%1").arg(++id,3,10,QChar('0'));
        s+=no+"  AX"+no+"    V     C        "+tc(src)+" "+tc(src+end-start)+" "+tc(start)+" "+tc(end)+"\r\n";
        s+="* FROM CLIP NAME: "+QFileInfo(cut.path).fileName()+"\r\n* SOURCE FILE: "+url(cut.path)+"\r\n\r\n";
    }
    return s.toUtf8();
}
Timeline readEdl(const QByteArray &bytes,int fallback) {
    Timeline t;
    t.fps=fallback;
    auto &lane=t.lane("主轨");
    const auto text=QString::fromUtf8(bytes);
    ensure(!text.contains(QChar::ReplacementCharacter),"EDL 请使用 UTF-8 编码");
    static const QRegularExpression event(R"(^\d+\s+(\S+)\s+(\S+)\s+(\S+)\s+(.+)$)");
    static const QRegularExpression tc(R"(^(\d{2}):(\d{2}):(\d{2}):(\d{2})$)");
    static const QRegularExpression spaces("\\s+");
    qint64 origin=-1;
    bool pending=false,knownFps=false;
    Cut current;
    auto add=[&]{
        if (!pending) return;
        t.append(lane,current);current={};pending=false;
    };
    for (const auto &line:text.split('\n')) {
        const auto s=line.trimmed();
        if (s.startsWith("FCM:",Qt::CaseInsensitive)) {
            ensure(s.contains("NON-DROP FRAME",Qt::CaseInsensitive),"不支持丢帧时间码");
        } else if (s.startsWith("* LUMACUT FPS:") && origin<0) {
            t.fps=s.section(':',1).trimmed().toInt();
            ensure(t.fps>0 && t.fps<=60,"EDL 帧率无效");knownFps=true;
        } else if (s.startsWith("* SOURCE FILE:",Qt::CaseInsensitive) && pending)
            current.path=s.mid(s.indexOf(':')+1).trimmed();
        else if (s.startsWith("* FROM CLIP NAME:",Qt::CaseInsensitive) && pending && current.path.isEmpty())
            current.path=s.mid(s.indexOf(':')+1).trimmed();
        else if (!s.isEmpty() && s.front().isDigit()) {
            add();
            auto e=event.match(s);
            ensure(e.hasMatch(),"EDL 事件格式不正确");
            if (!e.captured(2).contains('V')) {t.warn("已跳过独立音频事件。");continue;}
            ensure(e.captured(3)=="C","仅支持 CMX 3600 直切事件");
            auto times=e.captured(4).split(spaces,Qt::SkipEmptyParts);
            ensure(times.size()==4,"EDL 事件缺少出入点");
            auto frame=[&](const QString &value) {
                auto m=tc.match(value);
                int h=m.captured(1).toInt(),min=m.captured(2).toInt(),sec=m.captured(3).toInt(),f=m.captured(4).toInt();
                ensure(m.hasMatch() && h<24 && min<60 && sec<60 && f<t.fps,"时间码与帧率不匹配");
                return qint64(h*3600+min*60+sec)*t.fps+f;
            };
            auto in=frame(times[0]),out=frame(times[1]),start=frame(times[2]),end=frame(times[3]);
            ensure(out>in && end-start==out-in,"EDL 片段时长无效或包含变速");
            if (origin<0) origin=start;
            if (e.captured(1)=="BL") continue;
            auto ms=[&](qint64 f){return milliseconds(f*1000./t.fps);};
            current={QString{},ms(start-origin),ms(in),ms(end-origin)-ms(start-origin),0,false};pending=true;
        }
    }
    add();
    if (!knownFps) t.warn(QString("EDL 未记录帧率，按 %1 fps 解释。").arg(t.fps));
    t.warn("EDL 仅导入直切画面，时间线以首条事件为零点，素材的嵌入声音保持关联。");
    return t;
}

// OpenTimelineIO JSON. Clip.2 stores an active reference by key. Accept
// Clip.1 as well for older writers that still emit media_reference.
QByteArray otio(const Timeline &t) {
    auto time=[&](qint64 ms) {
        return QJsonObject{{"OTIO_SCHEMA","RationalTime.1"},{"rate",t.fps},{"value",ms*t.fps/1000.}};
    };
    auto range=[&](qint64 start,qint64 length) {
        return QJsonObject{{"OTIO_SCHEMA","TimeRange.1"},{"start_time",time(start)},{"duration",time(length)}};
    };
    QJsonArray lanes;
    for (const auto &lane:t.lanes) {
        QJsonArray children;
        qint64 next=0;
        for (const auto &cut:lane.cuts) {
            if (cut.at>next) children.append(QJsonObject{{"OTIO_SCHEMA","Gap.1"},{"source_range",range(0,cut.at-next)}});
            auto ref=QJsonObject{{"OTIO_SCHEMA","ExternalReference.1"},{"target_url",url(cut.path)},
                                 {"available_range",range(0,cut.available)}};
            children.append(QJsonObject{{"OTIO_SCHEMA","Clip.2"},{"name",QFileInfo(cut.path).fileName()},
                {"source_range",range(cut.in,cut.length)},{"active_media_reference_key","DEFAULT_MEDIA"},
                {"media_references",QJsonObject{{"DEFAULT_MEDIA",ref}}}});
            next=cut.at+cut.length;
        }
        lanes.append(QJsonObject{{"OTIO_SCHEMA","Track.1"},{"name",lane.name},{"kind",lane.audio?"Audio":"Video"},{"children",children}});
    }
    const QJsonObject meta{{"width",t.width},{"height",t.height},{"fps",t.fps}};
    const QJsonObject root{{"OTIO_SCHEMA","Timeline.1"},{"name","LumaCut"},{"global_start_time",time(0)},
        {"metadata",QJsonObject{{"LumaCut",meta}}},
        {"tracks",QJsonObject{{"OTIO_SCHEMA","Stack.1"},{"name","tracks"},{"children",lanes}}}};
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}
Timeline readOtio(const QByteArray &bytes,int fallback) {
    const auto root=parseObject(bytes);
    Timeline t;
    auto type=[](const QJsonObject &o){return o["OTIO_SCHEMA"].toString().section('.',0,0);};
    ensure(type(root)=="Timeline" && type(root["tracks"].toObject())=="Stack","OTIO 需要 Timeline 和 Stack");
    const auto meta=root["metadata"].toObject()["LumaCut"].toObject();
    auto rate=root["global_start_time"].toObject()["rate"].toDouble(meta["fps"].toInt(fallback));
    ensure(rate>=1 && rate<=60,"OTIO 帧率越界");
    t.fps=qRound(rate);
    if (t.fps!=rate) t.warn("非整数时间线帧率已取整，入出点按源时间换算到毫秒。");
    t.width=meta["width"].toInt(t.width);t.height=meta["height"].toInt(t.height);
    auto ms=[](const QJsonValue &value) {
        const auto v=value.toObject();
        ensure(v["value"].isDouble() && v["rate"].toDouble()>0,"OTIO 时间格式无效");
        return milliseconds(v["value"].toDouble()*1000/v["rate"].toDouble());
    };
    for (const auto &v:root["tracks"].toObject()["children"].toArray()) {
        const auto track=v.toObject();
        if (type(track)!="Track") {t.warn("跳过了嵌套时间线，仅导入音视频轨。");continue;}
        const auto kind=track["kind"].toString("Video");
        if (kind!="Audio" && kind!="Video") {t.warn("忽略了未知类型轨道。");continue;}
        auto &lane=t.lane(track["name"].toString(kind),kind=="Audio");
        qint64 next=0;
        for (const auto &item:track["children"].toArray()) {
            const auto edit=item.toObject();
            if (type(edit)=="Transition") {t.warn("转场已转换为直切。");continue;}
            const auto range=edit["source_range"].toObject();
            const auto duration=ms(range["duration"]);
            ensure(duration>0 && duration<=limitMs-next,"OTIO 剪辑时长无效");
            if (type(edit)=="Clip") {
                auto ref=edit["media_reference"].toObject();
                if (ref.isEmpty()) ref=edit["media_references"].toObject()[edit["active_media_reference_key"].toString("DEFAULT_MEDIA")].toObject();
                ensure(type(ref)=="ExternalReference","仅支持 OTIO 的 ExternalReference 本地素材");
                const auto available=ref["available_range"].toObject();
                const auto origin=available["start_time"].isObject()?ms(available["start_time"]):0;
                t.append(lane,Cut{ref["target_url"].toString(),next,ms(range["start_time"])-origin,duration,
                                 available["duration"].isObject()?ms(available["duration"]):0,lane.audio});
            } else if (type(edit)!="Gap") t.warn("未知轨道项已保留为空隙。");
            next+=duration;
        }
    }
    t.warn("OTIO 导入直切、轨道和空隙，忽略效果、标记和嵌套序列。");
    return t;
}

QByteArray fcpxml(const Timeline &t) {
    QByteArray bytes;
    QXmlStreamWriter w(&bytes);
    w.setAutoFormatting(true);w.writeStartDocument();w.writeDTD("<!DOCTYPE fcpxml>");
    auto attr=[&](QString name,QString value){w.writeAttribute(name,value);};
    auto time=[&](qint64 n){return QString("%1/%2s").arg(n).arg(t.fps);};
    w.writeStartElement("fcpxml");attr("version","1.10");
    w.writeStartElement("resources");
    w.writeEmptyElement("format");attr("id","r1");attr("frameDuration",time(1));
    attr("width",QString::number(t.width));attr("height",QString::number(t.height));
    QMap<QString,QString> assets;
    const auto &cuts=t.lanes.first().cuts;
    for (const auto &c:cuts) {
        if (assets.contains(c.path)) continue;
        auto id=QString("r%1").arg(assets.size()+2);
        assets.insert(c.path,id);
        w.writeStartElement("asset");attr("id",id);attr("name",QFileInfo(c.path).fileName());attr("start","0s");
        attr("duration",time(qMax<qint64>(1,frames(c.available,t.fps))));attr("format","r1");attr("hasVideo","1");
        if (c.audio) attr("hasAudio","1");
        w.writeEmptyElement("media-rep");attr("kind","original-media");attr("src",url(c.path));
        w.writeEndElement();
    }
    w.writeEndElement();
    w.writeStartElement("library");w.writeStartElement("event");attr("name","LumaCut");
    w.writeStartElement("project");attr("name","LumaCut");
    w.writeStartElement("sequence");attr("format","r1");attr("tcStart","0s");attr("tcFormat","NDF");
    attr("duration",time(frames(cuts.last().at+cuts.last().length,t.fps)));
    w.writeStartElement("spine");
    qint64 at=0;
    for (const auto &c:cuts) {
        auto start=frames(c.at,t.fps),end=frames(c.at+c.length,t.fps);
        ensure(end>start,"片段不足一帧，不能写入 FCPXML");
        if (start>at) {
            w.writeEmptyElement("gap");attr("offset",time(at));attr("duration",time(start-at));
        }
        w.writeEmptyElement("asset-clip");attr("ref",assets[c.path]);attr("name",QFileInfo(c.path).fileName());
        attr("offset",time(start));attr("start",time(frames(c.in,t.fps)));attr("duration",time(end-start));
        at=end;
    }
    w.writeEndDocument();
    ensure(!w.hasError(),"无法写入 FCPXML");
    return bytes;
}
double seconds(QString value) {
    static const QRegularExpression time(R"(^(-?\d{1,16})(?:/([1-9]\d{0,12}))?s$)");
    const auto match=time.match(value);
    ensure(match.hasMatch(),"FCPXML 时间无效");
    return match.captured(1).toDouble()/(match.captured(2).isEmpty()?1.:match.captured(2).toDouble());
}
Timeline readXml(const QByteArray &bytes,int fallback) {
    Timeline t;
    t.fps=fallback;
    auto &lane=t.lane("主轨");
    QXmlStreamReader x(bytes);
    x.setEntityExpansionLimit(1);
    struct Asset {QString path; qint64 start=0,length=0;bool audio=false;};
    struct Format {int width,height;double rate;};
    QMap<QString,Asset> assets;
    QMap<QString,Format> formats;
    QString asset;
    QStringList stack;
    qint64 origin=0,next=0;
    bool done=false;
    while (!x.atEnd()) {
        auto token=x.readNext();
        if (token==QXmlStreamReader::DTD)
            ensure(x.text().trimmed()==u"<!DOCTYPE fcpxml>","FCPXML 不允许自定义 DTD");
        ensure(token!=QXmlStreamReader::EntityReference,"FCPXML 不允许实体引用");
        if (x.isEndElement()) {
            if (x.name()==u"asset") asset.clear();
            if (x.name()==u"spine" && stack.value(stack.size()-2)=="sequence") done=true;
            if (!stack.isEmpty()) stack.removeLast();
            continue;
        }
        if (!x.isStartElement()) continue;
        const auto name=x.name().toString(),parent=stack.isEmpty()?QString{}:stack.last();
        ensure(stack.size()<64 && (!stack.isEmpty() || name=="fcpxml"),"无效或嵌套过深的 FCPXML");
        stack.append(name);
        const auto attrs=x.attributes();
        auto str=[&](const char *key){return attrs.value(QLatin1String(key)).toString();};
        auto ms=[&](const char *key,qint64 def=0){
            auto v=str(key);return v.isEmpty()?def:milliseconds(seconds(v)*1000);
        };
        if (parent=="resources" && name=="format") {
            ensure(formats.size()<maxEdits,"格式定义过多");
            formats[str("id")]={str("width").toInt(),str("height").toInt(),
                str("frameDuration").isEmpty()?double(fallback):1./seconds(str("frameDuration"))};
        } else if (parent=="resources" && name=="asset") {
            asset=str("id");
            ensure(!asset.isEmpty() && !assets.contains(asset) && assets.size()<maxEdits,"素材 ID 无效或过多");
            assets[asset]={str("src"),ms("start"),ms("duration"),str("hasAudio")=="1"};
        } else if (parent=="asset" && name=="media-rep" && !asset.isEmpty() && str("kind")=="original-media")
            assets[asset].path=str("src");
        else if (name=="sequence") {
            ensure(!done && stack.count("sequence")==1,"仅支持一个非嵌套 FCPXML 序列");
            origin=ms("tcStart");
            if (formats.contains(str("format"))) {
                auto f=formats.value(str("format"));
                ensure(f.rate>=1 && f.rate<=60,"FCPXML 时间线帧率越界");
                t.fps=qRound(f.rate);
                if (qAbs(f.rate-t.fps)>0.00001) t.warn("时间线帧率已取整。");
                if (f.width && f.height) {t.width=f.width;t.height=f.height;}
            }
        } else if (parent=="spine" && stack.value(stack.size()-3)=="sequence") {
            auto at=ms("offset",next+origin)-origin;
            if (name=="asset-clip" && str("lane").toInt()==0) {
                const auto a=assets.value(str("ref"));
                const auto in=ms("start",a.start)-a.start;
                auto end=at+ms("duration",a.length-in);
                t.append(lane,Cut{a.path,at,in,end-at,a.length,a.audio});next=end;
            } else if (name=="gap") next=at+ms("duration");
            else t.warn("已跳过连接片段、复合片段或其他非素材剪辑。");
        }
    }
    ensure(!x.hasError() && done,"FCPXML 格式不正确，或未找到主故事线");
    t.warn("FCPXML 仅导入主故事线的 asset-clip，忽略效果、标题、连接片段和变速映射。");
    return t;
}

// Resolve local files once. Missing files remain offline and relinkable.
// A gap on the first lane cannot be expressed by V1's ripple layout, so
// move that lane to a positioned video track without shifting later shots.
void importCuts(Context &ctx,Timeline &t,const QString &path) {
    ensure(t.count>0,"没有可导入的本地素材剪辑");
    ensure(t.width>=64 && t.width<=4096 && t.height>=64 && t.height<=4096 && t.width%2==0 && t.height%2==0,
           "交换工程的画布尺寸须为 64 至 4096 的偶数");
    Project project;
    project.width=t.width;project.height=t.height;project.fps=t.fps;
    const auto base=QFileInfo(path).absoluteDir();
    QStringList ids;
    QMap<QString,int> media;
    QSet<int> offline;
    int video=0,audio=5,index=0;
    for (const auto &lane:std::as_const(t.lanes)) {
        if (lane.cuts.isEmpty()) continue;
        qint64 next=0;
        bool gaps=false;
        for (const auto &cut:lane.cuts) {
            ensure(cut.at>=next,"同轨时间重叠或剪辑顺序不正确");
            gaps|=cut.at!=next;
            next=cut.at+cut.length;
        }
        if (!lane.audio && video==0 && gaps) {
            t.warn("首条视频轨包含空隙，已移至可定位的 V2，时间位置不变。");
            ++video;
        }
        int track;
        if (lane.audio && audio<9) track=audio++;
        else if (!lane.audio && video<3) track=video++;
        else track=project.addTrack(lane.audio?2:0,lane.name);
        ensure(track>=0,"交换工程轨道超出限制");
        if (!lane.name.trimmed().isEmpty()) project.tracks[track].name=lane.name.left(40);
        for (const auto &cut:lane.cuts) {
            if (ctx.cancelled && ctx.cancelled()) fail("CANCELLED","导入已取消");
            if (ctx.progress) ctx.progress(100*index/t.count,"导入剪辑");
            const auto file=localMedia(cut.path,base),key=file.toCaseFolded();
            ensure(cut.in+cut.length<=604800000,"源素材区间超过七天");
            if (!media.contains(key)) {
                Media m;
                const auto info=QFileInfo(file);
                if (info.isFile()) {
                    auto probed=readMedia(file);
                    ensure(probed.error.isEmpty(),"无法读取源素材 "+file+" "+probed.error);
                    m=probed.media;
                } else {
                    ensure(!info.exists(),"素材不是普通文件 "+file);
                    offline.insert(int(project.library.size()));
                    m.estimated=true;
                    const auto ext=info.suffix().toLower();
                    const bool image=QStringList{"jpg","png","bmp","webp","jpeg","tiff"}.contains(ext);
                    const bool sound=QStringList{"wav","mp3","aac","m4a","flac","ogg","opus"}.contains(ext);
                    m.kind=sound?MediaKind::Audio:image?MediaKind::Image:ext=="gif"?MediaKind::Gif:MediaKind::Video;
                    m.path=file;m.width=sound?0:t.width;m.height=sound?0:t.height;
                    m.hasAudio=sound || lane.audio || cut.audio;
                    m.audioStreams=m.hasAudio?1:0;
                }
                m.id=QString("m%1").arg(ids.size()+1,3,10,QChar('0'));
                ids.append(m.id);
                media.insert(key,int(project.library.size()));
                project.library.append(m);
            }
            const auto id=media.value(key);
            auto &m=project.library[id];
            if (offline.contains(id)) {
                m.durationMs=qMax(m.durationMs,qMax(cut.in+cut.length,cut.available));
                ensure(m.durationMs<=604800000,"离线媒体时长越界");
                if (lane.audio || cut.audio) {m.hasAudio=true;m.audioStreams=1;}
            }
            ensure(lane.audio?m.hasAudio:m.kind!=MediaKind::Audio,"素材类型与轨道不匹配 "+file);
            Clip c;
            c.id=QString("c%1").arg(++index,3,10,QChar('0'));
            c.media=m;c.inMs=cut.in;c.outMs=cut.in+cut.length;
            c.track=track;c.audioLane=lane.audio;c.startMs=track?cut.at:0;
            if (!c.isImage() && c.outMs>m.durationMs) {
                ensure(c.inMs<m.durationMs && c.outMs-m.durationMs<=qCeil(1000./t.fps),"剪辑区间超出源素材 "+file);
                c.outMs=m.durationMs;
                t.warn("源素材边界不足一帧的误差已裁齐。");
            }
            project.clips.append(c);
        }
    }
    if (!offline.isEmpty()) {
        t.warn(QString("%1 个素材离线。尺寸与时长按交换文件估计，渲染前请重新关联并核对。").arg(offline.size()));
        for (auto &c:project.clips) c.media=project.library[media.value(c.media.path.toCaseFolded())];
    }
    QString error;
    auto data=project.serialize("check.lcproj",error);
    Project checked;
    if (data.isEmpty() || !checked.deserialize("check.lcproj",data,error)) fail("INVALID_EXCHANGE",error);
    checkWorkspace(project);
    ctx.p=std::move(project);ctx.mediaIds=ids;
    ctx.file.clear();ctx.revision.clear();ctx.name=QFileInfo(path).completeBaseName();
}

QJsonObject exchange(Context &ctx,const QJsonObject &a) {
    const bool input=a["action"]=="exchange.import";
    const auto name=input?"file":"output";
    const auto path=absolute(a[name].toString());
    workspacePath(path);
    const auto type=QFileInfo(path).suffix().toLower();
    if (type!="edl" && type!="fcpxml" && type!="otio") fail("UNSUPPORTED_FORMAT","请选择 .edl、.fcpxml 或 .otio 文件");
    Timeline timeline;
    if (input) {
        const auto bytes=readFile(ctx.input(path),16*1024*1024);
        const auto fps=a["fps"].toInt(ctx.p.fps);
        timeline=type=="edl"?readEdl(bytes,fps):type=="otio"?readOtio(bytes,fps):readXml(bytes,fps);
        importCuts(ctx,timeline,path);
    } else {
        timeline=collect(ctx.p,type=="otio");
        const auto bytes=type=="edl"?edl(timeline):type=="otio"?otio(timeline):fcpxml(timeline);
        ensure(bytes.size()<=16*1024*1024,"交换文件超过 16 MiB，请拆分序列导出");
        const auto stage=ctx.stage(path);
        if (!ctx.dry) writeBytes(stage,bytes);
    }
    return timeline.summary(name,path,ctx.p.duration());
}
}
void registerExchange(Registry &r) {
    r.add("exchange.export","导出剪辑点与本地素材引用。EDL / FCPXML 输出主轨直切，OTIO 另含音视频多轨。请检查 warnings。",
          {{"output","string!"}},exchange,false);
    r.add("exchange.import","将 .edl、.fcpxml 或 .otio 直切时间线导入为新工程；fps 为缺省帧率，离线素材和不支持的效果会提示。",
          {{"file","string!"},{"fps","int[1,60]"}},exchange);
}
} // namespace cli
