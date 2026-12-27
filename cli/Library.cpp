#include "Cli.h"
#include "EditOps.h"
#include "MediaReader.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDirIterator>
#include <QFileInfo>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

namespace cli {
namespace {
const QStringList kinds{"video","image","audio","text","gif"};
QJsonObject metadata(const Media &m) {
    return {{"id",m.id},{"file",m.path},{"type",kinds.at(int(m.kind))},{"width",m.width},{"height",m.height},
        {"durationMs",m.durationMs},{"audioStreams",m.audioStreams},{"hasAudio",m.hasAudio},{"estimated",m.estimated},
        {"favorite",m.favorite},{"folder",m.folder},{"tags",m.tags},{"online",QFileInfo(m.path).isFile()}};
}
MediaResult probe(Context &ctx,const QString &file) {
    if (ctx.cancelled()) fail("CANCELLED","已取消");
    if (ctx.planned(file)) fail("UNCOMMITTED_MEDIA","请在任务提交后再将输出作为素材使用 "+file);
    auto result=readMedia(ctx.input(file));
    if (!result.error.isEmpty()) fail("INVALID_MEDIA",file+" "+result.error);
    result.media.path=absolute(file);
    return result;
}
void annotate(Media &m,const QJsonObject &a) {
    if (a.contains("folder")) m.folder=a["folder"].toString();
    if (a.contains("tags")) m.tags=a["tags"].toString();
    if (a.contains("favorite")) m.favorite=a["favorite"].toBool();
}
QString insert(Context &ctx,Media m,QString id) {
    auto &p=ctx.p;
    int existing=p.mediaIndex(m.path);
    if (existing>=0) {
        if (!id.isEmpty() && ctx.mediaIds.at(existing)!=id)
            fail("DUPLICATE_MEDIA","同一文件已经注册为 "+ctx.mediaIds.at(existing));
        return ctx.mediaIds.at(existing);
    }
    if (id.isEmpty()) {
        int n=int(p.library.size())+1;
        do {id=QString("m%1").arg(n++,3,10,QChar('0'));} while (ctx.mediaIds.contains(id));
    }
    if (id.size()>128 || id.trimmed().isEmpty() || ctx.mediaIds.contains(id))
        fail("INVALID_ID","素材 ID 无效或重复 "+id);
    m.id=id;
    p.library.append(m);
    ctx.mediaIds.append(id);
    return id;
}
QJsonObject scan(Context &ctx,const QJsonObject &a) {
    const auto folder=absolute(a["folder"].toString());
    if (!QFileInfo(folder).isDir() || !QFileInfo(folder).isReadable())
        fail("INVALID_PATH","无法读取素材目录 "+folder);
    const auto order=a["sort"].toString("name");
    const auto kind=a["type"].toString("all");
    const QStringList formats=QString("mp4 mov avi mkv m4v webm mpg mpeg ts m2ts mts wmv flv 3gp jpg jpeg png gif bmp webp mp3 wav m4a aac flac ogg opus").split(' ');
    QStringList paths;
    QDirIterator files(folder,QDir::Files|QDir::Readable|QDir::NoSymLinks,
        a["recursive"].toBool(true)?QDirIterator::Subdirectories:QDirIterator::NoIteratorFlags);
    while (files.hasNext()) {
        if (ctx.cancelled()) fail("CANCELLED","已取消扫描");
        const auto file=files.next();
        if (formats.contains(files.fileInfo().suffix().toLower())) paths<<file;
    }
    paths.sort(Qt::CaseInsensitive);
    struct Item {Media m; qint64 time; QString recorded;};
    QVector<Item> items;
    QJsonArray skipped,ids,list;
    for (int i=0;i<paths.size();++i) {
        const auto &file=paths.at(i);
        ctx.progress(i*100/paths.size(),QFileInfo(file).fileName());
        if (ctx.cancelled()) fail("CANCELLED","已取消扫描");
        auto result=readMedia(file);
        if (!result.error.isEmpty()) {
            if (a["strict"].toBool()) fail("INVALID_MEDIA",file+" "+result.error);
            skipped.append(QJsonObject{{"file",file},{"error",result.error}});
            continue;
        }
        if (kind!="all" && kinds.at(int(result.media.kind))!=kind) continue;
        auto time=QDateTime::fromString(result.recordedAt,Qt::ISODateWithMs);
        if (order=="modified" || !time.isValid()) time=QFileInfo(file).lastModified();
        result.media.folder=QDir(folder).relativeFilePath(QFileInfo(file).absolutePath());
        if (result.media.folder==".") result.media.folder.clear();
        items.append({result.media,time.toMSecsSinceEpoch(),result.recordedAt});
    }
    if (order!="name") std::stable_sort(items.begin(),items.end(),[&](const Item &a,const Item &b){
        return order=="duration"?a.m.durationMs<b.m.durationMs:a.time<b.time;
    });
    for (const auto &item:std::as_const(items)) {
        const auto id=insert(ctx,item.m,{});
        auto info=metadata(ctx.p.library.at(mediaIndex(ctx,id)));
        info["recordedAt"]=item.recorded;
        list.append(info);ids.append(id);
    }
    return {{"items",list},{"ids",ids},{"skipped",skipped}};
}
QJsonObject duplicates(Context &ctx,const QJsonObject &) {
    QMap<qint64,QStringList> sizes;
    QJsonArray groups,offline;
    for (const auto &m:std::as_const(ctx.p.library)) {
        QFileInfo file(m.path);
        if (!file.isFile()) offline.append(m.id);
        else sizes[file.size()]<<m.id;
    }
    for (const auto &sameSize:std::as_const(sizes)) {
        if (sameSize.size()<2) continue;
        QMap<QByteArray,QStringList> matches;
        for (const auto &id:sameSize) {
            QFile f(ctx.p.library.at(mediaIndex(ctx,id)).path);
            if (!f.open(QIODevice::ReadOnly)) fail("READ_FAILED",f.fileName());
            QCryptographicHash hash(QCryptographicHash::Sha256);
            while (!f.atEnd()) {
                if (ctx.cancelled()) fail("CANCELLED","已取消查重");
                auto block=f.read(1024*1024);
                if (block.isEmpty()) fail("READ_FAILED",f.fileName());
                hash.addData(block);
            }
            matches[hash.result()]<<id;
        }
        for (const auto &group:std::as_const(matches)) if (group.size()>1) groups.append(QJsonArray::fromStringList(group));
    }
    return {{"groups",groups},{"offline",offline}};
}
void checkSequence(const Project &p,const QString &name,QJsonArray &issues,QSet<QString> &allUsed) {
    auto issue=[&](QString type,QString id,QString detail) {
        issues.append(QJsonObject{{"code",type},{"id",id},{"detail",detail},{"sequence",name}});
    };
    QSet<QString> used;
    for (const auto &c:p.clips) {
        if (!c.isText()) used.insert(c.media.path);
        if (!c.lut.isEmpty() && !QFileInfo(c.lut).isFile()) issue("OFFLINE_LUT",c.id,c.lut);
        if (!c.caption.isEmpty() && !c.fx.contains("shape") && !c.fx.value("adjustment").toBool()
            && !c.font.isEmpty() && !QFontDatabase::hasFamily(c.font)) issue("MISSING_FONT",c.id,c.font);
        if (c.media.hasAudio && c.fx.value("audioStream").toInt()>=qMax(1,c.media.audioStreams))
            issue("AUDIO_STREAM",c.id,c.media.path);
    }
    allUsed.unite(used);
    for (const auto &m:p.library) {
        if (!QFileInfo(m.path).isFile()) issue(used.contains(m.path)?"OFFLINE_MEDIA":"UNUSED_OFFLINE",m.id,m.path);
        else if (m.estimated) issue("UNVERIFIED_MEDIA",m.id,m.path);
    }
    for (int i=0;i<p.tracks.size();++i) if (p.trackKind(i)==1) {
        qint64 end=0;
        QString prev;
        const auto rows=p.subtitleRows(i);
        for (const auto &row:rows) {
            const auto &c=p.clips.at(row.second);
            // Several title layers may intentionally appear at the same time.
            if (c.fx.value("title").toBool()) continue;
            if (row.first<end) issue("SUBTITLE_OVERLAP",c.id,prev);
            if (row.first+c.duration()>end) {end=row.first+c.duration();prev=c.id;}
        }
    }
    if (p.rangeOut && (p.rangeIn>=p.rangeOut || p.rangeOut>p.duration())) issue("INVALID_RANGE","","请检查入点和出点");
}
QJsonObject check(Context &ctx,const QJsonObject &) {
    const auto &p=ctx.p;
    QJsonArray issues;
    QSet<QString> used;
    checkSequence(p,p.activeSequence,issues,used);
    for (auto i=p.sequences.cbegin();i!=p.sequences.cend();++i)
        if (i.value()) checkSequence(*i.value(),i.key(),issues,used);
    return {{"ok",issues.isEmpty()},{"issues",issues},{"usedMedia",used.size()},{"sequences",p.sequences.size()+1}};
}

QJsonObject relink(Context &ctx,const QJsonObject &a) {
    const auto source=a["sequence"].toString(ctx.p.activeSequence);
    const auto id=a["id"].toString();
    QString original;
    if (source==ctx.p.activeSequence) original=ctx.p.library.at(mediaIndex(ctx,id)).path;
    else {
        const auto sequence=ctx.p.sequences.value(source);
        if (!sequence) fail("NO_SEQUENCE","没有该序列 "+source);
        for (const auto &media:sequence->library)
            if (media.id==id) {original=media.path;break;}
        if (original.isEmpty()) fail("UNKNOWN_MEDIA","在指定序列中找不到素材 "+id);
    }
    const auto actual=probe(ctx,a["file"].toString()).media;
    QJsonArray changed;
    QJsonObject result;
    auto update=[&](Project &p,const QString &name) {
        const int index=p.mediaIndex(original);
        if (index<0) return false;
        const int duplicate=p.mediaIndex(actual.path);
        auto &old=p.library[index];
        if ((duplicate>=0 && duplicate!=index) || actual.kind!=old.kind ||
            (!old.estimated && (old.width!=actual.width || old.height!=actual.height ||
                old.hasAudio!=actual.hasAudio || (actual.kind!=MediaKind::Image && old.durationMs!=actual.durationMs))))
            fail("MEDIA_MISMATCH","素材参数不符或已在库中，序列 "+name);
        auto replacement=actual;
        replacement.id=old.id;replacement.folder=old.folder;replacement.tags=old.tags;replacement.favorite=old.favorite;
        for (auto &clip:p.clips) {
            if (clip.isText() || clip.media.path!=old.path) continue;
            if ((clip.isAudio() && !actual.hasAudio) ||
                (actual.hasAudio && clip.fx.value("audioStream").toInt()>=qMax(1,actual.audioStreams)) ||
                (!clip.isImage() && (clip.freeze?clip.inMs+1:clip.outMs)>actual.durationMs))
                fail("MEDIA_MISMATCH","新素材不满足已用区间或音轨要求，序列 "+name+"，片段 "+clip.id);
            clip.media=replacement;
        }
        old=replacement;
        changed.append(name);
        if (name==source) result=metadata(old);
        return true;
    };
    Project next=ctx.p;
    update(next,next.activeSequence);
    for (auto it=next.sequences.begin();it!=next.sequences.end();++it) {
        if (!it.value()) continue;
        Project copy=*it.value();
        if (update(copy,it.key())) it.value()=std::make_shared<const Project>(std::move(copy));
    }
    ctx.p=std::move(next);
    result["sequences"]=changed;
    return result;
}
}
QJsonObject inspect(const Context &ctx,const QJsonObject &a) {
    const auto &p=ctx.p;
    const auto part=a["scope"].toString("all");
    const int offset=a["offset"].toInt(),limit=a["limit"].toInt(10000);
    QJsonObject result{{"name",ctx.name},{"file",ctx.file},{"width",p.width},{"height",p.height},{"fps",p.fps},
        {"durationMs",p.duration()},{"mainDurationMs",p.mainDuration()},{"sequence",p.activeSequence},{"sequenceCount",p.sequences.size()+1},{"clipCount",p.clips.size()},
        {"mediaCount",p.library.size()},{"trackCount",p.tracks.size()},{"ripple",p.ripple},
        {"background",p.background},{"blurBackground",p.blurBackground},
        {"rangeIn",p.rangeIn},{"rangeOut",p.rangeOut},{"loop",p.loop}};
    if (part=="summary") return result;
    QJsonArray tracks,clips,media,markers;
    QHash<QString,QString> ids;
    for (const auto &m:p.library) ids[m.path]=m.id;
    if (part=="all" || part=="media") {
        for (int i=offset;i<p.library.size() && media.size()<limit;++i) media.append(metadata(p.library.at(i)));
        result["media"]=media;
    }
    if (part=="all" || part=="tracks") {
        for (int i=0;i<p.tracks.size();++i) {
            const auto &t=p.tracks.at(i);
            tracks.append(QJsonObject{{"track",trackName(p,i)},{"name",t.name},{"locked",t.locked},
                {"hidden",t.hidden},{"muted",t.muted},{"ripple",t.ripple},{"order",t.order},{"height",t.height},
                {"fx",QJsonObject::fromVariantMap(t.fx)}});
        }
        for (const auto t:p.markers) markers.append(t);
        result["tracks"]=tracks;result["markers"]=markers;
    }
    if (part=="all" || part=="clips") {
        QString error;
        const auto raw=p.serialize("timeline.lcproj",error);
        if (raw.isEmpty()) fail("INVALID_PROJECT",error);
        const auto data=QJsonDocument::fromJson(raw).object()["clips"].toArray();
        const auto times=EditOps::starts(p);
        const int track=a.contains("track")?trackIndex(p,a["track"].toString()):-1;
        const int index=a.contains("id")?clipIndex(p,a["id"].toString()):-1;
        int count=0;
        for (int i=0;i<p.clips.size();++i) {
            const auto &c=p.clips.at(i);
            if ((index>=0 && i!=index) || (track>=0 && c.track!=track)) continue;
            if (count++<offset || clips.size()>=limit) continue;
            auto row=data[i].toObject();
            row.remove("source");row.remove("startMs");
            row["track"]=trackName(p,c.track);row["start"]=times.at(i);
            row["end"]=times.at(i)+c.duration();row["durationMs"]=c.duration();
            if (!c.isText()) row["media"]=ids.value(c.media.path);
            if (!c.lut.isEmpty()) row["lut"]=c.lut;
            clips.append(row);
        }
        result["clips"]=clips;result["matchedClips"]=count;
    }
    return result;
}

void registerLibrary(Registry &r) {
    r.add("inspect","查询工程、轨道、素材与时间线片段。offset 和 limit 分页，id、track 筛选片段。",
          {{"scope","enum(all|summary|tracks|media|clips)"},{"track","string"},{"id","string"},
           {"offset","int[0,10000000]"},{"limit","int[1,100000]"}},inspect,false);
    r.add("project.check","检查全部序列的缺失素材、待确认媒体、字体、LUT、音流和同轨字幕重叠，返回带序列名的 issues。",{},check,false);
    r.add("media.import","导入本地文件，返回 mediaId。同路径复用原素材。",
        {{"file","string!"},{"id","string"},{"folder","string"},{"tags","string"},{"favorite","bool"}},
        [](Context &ctx,const QJsonObject &a)->QJsonObject{
            auto found=probe(ctx,a["file"].toString());
            annotate(found.media,a);
            auto id=insert(ctx,found.media,a["id"].toString());
            auto result=metadata(ctx.p.library.at(mediaIndex(ctx,id)));
            result["mediaId"]=id; result["recordedAt"]=found.recordedAt;
            return result;
        });
    r.add("media.scan","递归导入文件夹。sort=recorded 按拍摄时间排序，无时间时按修改时间。strict 默认 false。",
        {{"folder","string!"},{"recursive","bool"},{"strict","bool"},{"type","enum(all|video|audio|gif|image)"},
        {"sort","enum(name|recorded|modified|duration)"}},scan);
    r.add("media.info","通过 id 查询素材，或传 file 探测文件。",
        {{"id","string"},{"file","string"}},[](Context &ctx,const QJsonObject &a) {
            if (a.contains("id")==a.contains("file")) fail("INVALID_ARGUMENT","id 和 file 需二选一");
            if (a.contains("id")) return metadata(ctx.p.library.at(mediaIndex(ctx,a["id"].toString())));
            const auto found=probe(ctx,a["file"].toString());
            auto row=metadata(found.media);row["recordedAt"]=found.recordedAt;return row;
        },false);
    r.add("media.update","设置素材分组、标签和收藏。",{{"id","string!"},{"folder","string"},{"tags","string"},{"favorite","bool"}},
        [](Context &ctx,const QJsonObject &a){
            auto &m=ctx.p.library[mediaIndex(ctx,a["id"].toString())];
            annotate(m,a);
            for (auto &c:ctx.p.clips) if (c.media.path==m.path) c.media=m;
            return metadata(m);
        });
    r.add("media.relink","按指定序列（默认当前）的素材 ID 重新关联所有序列中的同一路径。离线估算素材核对已用区间后更新参数。",
        {{"id","string!"},{"file","string!"},{"sequence","string"}},relink);
    r.add("media.remove","从库中移除未使用素材，保留源文件。",{{"id","string!"}},
        [](Context &ctx,const QJsonObject &a)->QJsonObject{
            int i=mediaIndex(ctx,a["id"].toString());
            for (const auto &c:std::as_const(ctx.p.clips))
                if (c.media.path==ctx.p.library.at(i).path) fail("MEDIA_IN_USE","时间线仍在引用此素材");
            ctx.p.library.removeAt(i); ctx.mediaIds.removeAt(i);return {{"removed",true}};
        });
    r.add("media.duplicates","按大小和逐块内容摘要查重，保留原文件。",{},duplicates,false);
    r.add("media.proxy","生成低清预览代理，divisor 为 2、4 或 8。",{{"id","string!"},{"divisor","int[2,8]"}},
        [](Context &ctx,const QJsonObject &a)->QJsonObject{
            const auto &m=ctx.p.library.at(mediaIndex(ctx,a["id"].toString()));
            const auto d=a["divisor"].toInt(2);
            if (m.kind!=MediaKind::Video || (d!=2 && d!=4 && d!=8)) fail("INVALID_ARGUMENT","请选择视频和 2、4 或 8 倍降采样");
            if(ctx.dry) return {{"planned",true}};
            QString error;const auto path=createProxy(m,d,error,ctx.cancelled);
            if (path.isEmpty()) fail(ctx.cancelled()?"CANCELLED":"PROXY_FAILED",error);
            return {{"file",path}};
        },false);
}
}
