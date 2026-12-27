#include "AnalysisInternal.h"
#include "EditOps.h"
#include "MediaReader.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace cli::analysis {
void checkStop(const Context &ctx) {
    if (ctx.cancelled && ctx.cancelled()) fail("CANCELLED","分析已取消");
}

QString ffmpeg() {
    const auto exe=toolPath("ffmpeg");
    if (exe.isEmpty()) fail("MISSING_TOOL","未找到 ffmpeg");
    return exe;
}

QString seconds(qint64 ms) { return QString::number(ms/1000.,'f',3); }

// Decode incrementally. Keep binary stdout separate from bounded diagnostics,
// never invoke a shell, and reap our child even if the consumer rejects data.
void stream(Context &ctx,const QString &program,const QStringList &args,
            const std::function<void(const QByteArray &)> &consume,const QString &stdinFile) {
    checkStop(ctx);
    QProcess child;
    child.setStandardInputFile(stdinFile.isEmpty()?QProcess::nullDevice():stdinFile);
    if (!stdinFile.isEmpty()) child.setWorkingDirectory(QFileInfo(program).absolutePath());
    child.start(program,args,QIODevice::ReadOnly);
    if (!child.waitForStarted(5000)) fail("TOOL_FAILED",child.errorString());
    QElapsedTimer idle;idle.start();
    QByteArray diagnostic;
    try {
        do {
            child.waitForReadyRead(80);
            checkStop(ctx);
            const auto chunk=child.readAllStandardOutput();
            const auto warnings=child.readAllStandardError();
            if (!warnings.isEmpty()) diagnostic=(diagnostic+warnings).right(2048);
            if (!chunk.isEmpty()) {idle.restart();consume(chunk);}
            if (idle.elapsed()>120000) fail("TOOL_TIMEOUT","分析程序超过两分钟没有返回数据");
        } while (child.state()!=QProcess::NotRunning);
    } catch (...) {
        if (child.state()!=QProcess::NotRunning) {child.kill();child.waitForFinished(4000);}
        throw;
    }
    if (child.exitStatus()!=QProcess::NormalExit || child.exitCode())
        fail("ANALYSIS_FAILED",QFileInfo(program).fileName()+" "+QString::fromUtf8(diagnostic));
}

Source source(Context &ctx,const Json &a,bool allowAudio) {
    if (a.contains("id")==a.contains("file")) fail("INVALID_ARGUMENT","id 和 file 须指定其中一项");
    Media m;
    if (a.contains("id")) {
        m=ctx.p.library.at(mediaIndex(ctx,a["id"].toString()));
        if (!QFileInfo(m.path).isFile()) fail("OFFLINE_MEDIA","请重新关联素材 "+m.path);
    } else {
        const auto path=absolute(a["file"].toString());
        if (ctx.planned(path)) fail("UNCOMMITTED_MEDIA","请在任务提交后分析新素材");
        auto result=readMedia(path);
        if (!result.error.isEmpty()) fail("INVALID_MEDIA",result.error);
        m=result.media;
    }
    if (!allowAudio && (m.kind==MediaKind::Audio || m.width<1 || m.height<1))
        fail("NO_VIDEO","所选素材没有画面");
    const qint64 start=a["start"].toInteger(),end=a["end"].toInteger(m.durationMs);
    if (start<0 || start>=end || end>m.durationMs) fail("INVALID_RANGE","素材时间区间无效");
    return {m,start,end};
}

QStringList input(const Source &s) {
    QStringList args{"-hide_banner","-nostdin","-v","error","-filter_threads","1",
                     "-threads","2","-protocol_whitelist","file,pipe"};
    if (s.media.kind!=MediaKind::Image)
        args<<"-ss"<<seconds(s.start)<<"-t"<<seconds(s.duration());
    args<<"-i"<<s.media.path<<"-map"<<"0:V:0"<<"-an"<<"-sn"<<"-dn";
    return args;
}

Json streams(Context &ctx,const Source &s) {
    auto exe=toolPath("ffprobe");
    if (exe.isEmpty()) fail("MISSING_TOOL","未找到 ffprobe");
    QByteArray bytes;
    stream(ctx,exe,{"-v","error","-protocol_whitelist","file,pipe","-show_entries",
        "format=format_name,bit_rate:chapter=start_time,end_time:chapter_tags=title:"
        "stream=index,codec_type,codec_name,width,height,pix_fmt,sample_rate,channels,channel_layout,avg_frame_rate,color_space,color_transfer,color_primaries:"
        "stream_tags=language:stream_disposition=attached_pic","-of","json",s.media.path},[&](const QByteArray &chunk) {
        if (bytes.size()+chunk.size()>8*1024*1024) fail("TOO_LARGE","媒体元数据过大");
        bytes+=chunk;
    });
    const auto obj=parseObject(bytes);
    Array chapters;
    for (const auto &val:obj["chapters"].toArray()) {
        const auto row=val.toObject();
        const auto begin=qRound64(row["start_time"].toString().toDouble()*1000);
        const auto end=qRound64(row["end_time"].toString().toDouble()*1000);
        if (begin>=s.end || end<=s.start || end<=begin) continue;
        chapters.append(Json{{"title",row["tags"].toObject()["title"]},{"start",qMax(s.start,begin)},{"end",qMin(s.end,end)}});
    }
    return {{"format",obj["format"]},{"streams",obj["streams"]},{"chapters",chapters}};
}

QImage frameAt(Context &ctx,const Media &m,qint64 at,int maxSize) {
    if (at<0 || at>=m.durationMs) fail("INVALID_RANGE","提取帧时间超出素材");
    const QSize target=QSize(m.width,m.height).scaled(maxSize,maxSize,Qt::KeepAspectRatio).expandedTo(QSize(1,1));
    const auto expected=target.width()*target.height()*3;
    // An accurate seek may land after the last decoded video frame, notably
    // when an audio track extends beyond it. Retry with a small pre-roll.
    for (const qint64 seek : {at,qMax<qint64>(0,at-100)}) {
        auto args=input({m,seek,m.durationMs});
        args<<"-frames:v"<<"1"<<"-vf"<<QString("scale=%1:%2:flags=area").arg(target.width()).arg(target.height())
            <<"-pix_fmt"<<"rgb24"<<"-threads"<<"1"<<"-f"<<"rawvideo"<<"pipe:1";
        QByteArray bytes;
        stream(ctx,ffmpeg(),args,[&](const QByteArray &block) {
            if (bytes.size()+block.size()>expected) fail("ANALYSIS_FAILED","单帧数据过长");
            bytes+=block;
        });
        if (bytes.size()==expected)
            return QImage(reinterpret_cast<const uchar *>(bytes.constData()),target.width(),target.height(),
                          target.width()*3,QImage::Format_RGB888).copy();
        if (!at || m.kind==MediaKind::Image) break;
    }
    fail("NO_FRAME","无法在素材 "+QString::number(at)+" 毫秒处解码画面");
}

QVector<qint64> timesFor(const Source &s,const Json &a,int count) {
    QVector<qint64> result;
    if (a.contains("times")) {
        const auto list=a["times"].toArray();
        if (a.contains("count") || a.contains("mode") || list.isEmpty() || list.size()>96)
            fail("INVALID_ARGUMENT","times 应包含 1 至 96 个毫秒值，且不可同时传入 count、mode");
        for (const auto &v:list) {
            const auto time=v.toInteger(-1);
            if (time<s.start || time>=s.end) fail("INVALID_RANGE","times 包含区间以外的时间或非整数");
            result.append(time);
        }
    } else {
        count=s.media.kind==MediaKind::Image?1:qMin(count,int(s.duration()));
        for (int i=0;i<count;++i) result.append(s.start+s.duration()*(2*i+1)/(2*count));
    }
    return result;
}

// FFmpeg emits one timestamp and one float for each frame. Process scores
// online, without storing the decoded movie or flooding JSON with frames.
template<typename F>
void measure(Context &ctx,const Source &s,const QString &filter,const QByteArray &tag,
             int weight,const QString &name,F emitValue) {
    auto args=input(s);
    args<<"-vf"<<filter+",metadata=mode=print:key="+QString::fromLatin1(tag)+":file=-:direct=1"
        <<"-f"<<"null"<<"-";
    QByteArray pending;
    qint64 at=-1;
    int last=-1,samples=0;
    auto parse=[&](QByteArray line) {
        if (line.startsWith("frame:")) {
            const int i=line.indexOf("pts_time:");
            bool ok=false;
            const double t=i<0?0:line.mid(i+9).trimmed().toDouble(&ok);
            at=ok && std::isfinite(t) && t>=0 && t<604801 ? s.start+qRound64(t*1000) : -1;
        } else if (line.startsWith(tag+'=') && at>=s.start && at<s.end) {
            const auto pct=int((at-s.start)*weight/s.duration());
            if (pct>last) {last=pct;ctx.progress(pct,name);}
            bool ok=false;
            const auto value=line.mid(tag.size()+1).trimmed().toDouble(&ok);
            emitValue(at,value,ok && std::isfinite(value));
            ++samples;
        }
    };
    stream(ctx,ffmpeg(),args,[&](const QByteArray &part) {
        pending+=part;
        int pos=0;
        while (true) {
            const int end=pending.indexOf('\n',pos);
            if (end<0) break;
            parse(pending.mid(pos,end-pos));pos=end+1;
        }
        pending.remove(0,pos);
        if (pending.size()>4096) fail("ANALYSIS_FAILED","分析工具输出异常");
    });
    if (!pending.isEmpty()) parse(pending);
    if (!samples) fail("NO_FRAME","所选区间没有可分析的画面");
}

QVector<Cut> scenes(Context &ctx,const Source &s,const Json &a,int weight) {
    QVector<Cut> cuts{{s.start,0}};
    const auto minimum=a["minSceneMs"].toInteger(350);
    const auto threshold=a["threshold"].toDouble(10.);
    if (s.media.kind!=MediaKind::Image) {
        // RGB instead of luma only: same-luminance colour changes are cuts too.
        measure(ctx,s,"scale=160:90:flags=area,format=gbrp,scdet","lavfi.scd.score",weight,"分析镜头边界",
                [&](qint64 time,double score,bool valid) {
            if (!valid || score<threshold || time-cuts.last().time<minimum || s.end-time<minimum) return;
            if (cuts.size()>=10000) fail("TOO_LARGE","镜头数量超过上限，请提高阈值或缩小区间");
            cuts.append({time,score});
        });
    }
    cuts.append({s.end,0});
    return cuts;
}

namespace {
Json sceneList(Context &ctx,const Json &a) {
    const bool details=a["action"]=="media.analyze";
    const auto s=source(ctx,a,details);
    const auto &m=s.media;
    Json result{{"file",m.path},{"id",m.id},{"start",s.start},{"end",s.end},{"durationMs",m.durationMs}};
    if (details) {
        result.insert("width",m.width);result.insert("height",m.height);
        result.insert("hasAudio",m.hasAudio);result.insert("audioStreams",m.audioStreams);
        const auto info=streams(ctx,s);
        for (auto it=info.begin();it!=info.end();++it) result[it.key()]=it.value();
        if (m.kind==MediaKind::Audio || !a["scenes"].toBool(true)) return result;
    }
    if (ctx.dry) {result["deferred"]=true;return result;}
    const auto shots=scenes(ctx,s,a);
    Array segments,times;
    for (int i=1;i<shots.size();++i) {
        const auto &shot=shots[i-1];
        const auto length=shots[i].time-shot.time;
        if (i>1) times.append(shot.time);
        segments.append(Json{{"start",shot.time},{"end",shots[i].time},{"durationMs",length},
                             {"time",shot.time+length/2},{"score",shot.score}});
    }
    result["cuts"]=times;result["scenes"]=segments;result["count"]=segments.size();
    return result;
}

Json blur(Context &ctx,const Json &a) {
    const auto s=source(ctx,a);
    const auto threshold=a["threshold"].toDouble(8.);
    const auto minimum=a["minDurationMs"].toInteger(300);
    const auto fps=a["fps"].toInt(4);
    if (ctx.dry) return {{"deferred",true}};
    int measured=0,unknown=0;
    qint64 since=-1;
    double peak=0;
    Array intervals;
    auto close=[&](qint64 end) {
        if (since>=0 && end-since>=minimum) {
            if (intervals.size()>=10000) fail("TOO_LARGE","模糊区间过多，请缩小范围");
            intervals.append(Json{{"start",since},{"end",end},{"durationMs",end-since},{"peak",peak}});
        }
        since=-1;peak=0;
    };
    const QString sample=s.media.kind==MediaKind::Image ? QString() :
        QString("fps=fps=%1:round=up:eof_action=pass,").arg(fps);
    measure(ctx,s,sample+"scale='min(640,iw)':-2:flags=area,blurdetect=low=0.05:high=0.1",
            "lavfi.blur",100,"分析画面清晰度",[&](qint64 at,double score,bool valid) {
        if (valid) ++measured;else ++unknown;
        if (!valid || score<threshold) {close(at);return;}
        if (since<0) since=at;
        peak=qMax(peak,score);
    });
    close(s.end);
    return {{"file",s.media.path},{"threshold",threshold},{"measured",measured},{"unscored",unknown},
            {"intervals",intervals},{"count",intervals.size()}};
}
Json representatives(Context &ctx,const Json &a) {
    const bool sheet=a["action"]=="media.contactSheet";
    const auto s=source(ctx,a);
    const bool byScene=!a.contains("times") && a["mode"].toString(sheet?"uniform":"scene")=="scene";
    const int count=a["count"].toInt(sheet?12:24);
    QVector<qint64> times;
    if (!byScene) times=timesFor(s,a,count);
    if (a.contains("output") && a["output"].toString().trimmed().isEmpty()) fail("INVALID_OUTPUT","输出路径不能为空");
    const auto path=a["output"].toString();
    const auto ext=QFileInfo(path).suffix().toLower();
    if (sheet && !QStringList{"png","jpg","jpeg"}.contains(ext)) fail("INVALID_FORMAT","缩略图集支持 PNG 或 JPEG");
    const int cols=a["columns"].toInt(4),cell=a["cellWidth"].toInt(256),height=cell*9/16;
    const auto maxPixels=qint64(cols)*(cell+4)*((count+cols-1)/cols)*(height+32);
    if (sheet && byScene && maxPixels>48000000) fail("TOO_LARGE","缩略图集尺寸过大，请减少张数或缩小宽度");
    if (sheet && !byScene && qint64(cols)*(cell+4)*((times.size()+cols-1)/cols)*(height+32)>48000000)
        fail("TOO_LARGE","缩略图集尺寸过大，请减少张数或缩小宽度");
    const auto dest=path.isEmpty()?QString():ctx.stage(path);
    if (ctx.dry) return {{"deferred",true},{"output",path}};
    if (byScene) {
        const auto cuts=scenes(ctx,s,a,50);
        const int total=int(cuts.size())-1;
        const int used=qMin(count,total);
        for (int i=0;i<used;++i) {
            const int slot=(2*i+1)*total/(2*used);
            times<<((cuts[slot].time+cuts[slot+1].time)/2);
        }
    }
    if (!sheet && !dest.isEmpty() && !QDir().mkdir(dest)) fail("INVALID_OUTPUT","无法建立代表帧目录 "+path);
    QImage canvas;
    if (sheet) {
        canvas=QImage(cols*(cell+4),int((times.size()+cols-1)/cols)*(height+32),QImage::Format_RGB32);
        if (canvas.isNull()) fail("TOO_LARGE","无法建立缩略图集");
        canvas.fill(QColor("#10161E"));
    }
    Array frames;
    const int offset=byScene?50:0;
    for (int i=0;i<times.size();++i) {
        const auto at=times[i];
        Json row{{"time",at},{"timecode",timeCode(at)}};
        if (!dest.isEmpty()) {
            ctx.progress(offset+(100-offset)*i/int(times.size()),"提取画面 "+timeCode(at));
            const auto image=frameAt(ctx,s.media,at,sheet?cell:a["maxSize"].toInt(640));
            if (sheet) {
                const int x=(i%cols)*(cell+4)+2,y=(i/cols)*(height+32)+2;
                const auto size=image.size().scaled(cell,height,Qt::KeepAspectRatio);
                const QRect rect(x+(cell-size.width())/2,y+(height-size.height())/2,size.width(),size.height());
                QPainter paint(&canvas);
                paint.setRenderHint(QPainter::SmoothPixmapTransform);
                paint.drawImage(rect,image);
                QFont font("Consolas");font.setPixelSize(qBound(12,cell/13,18));paint.setFont(font);
                paint.setPen(QColor("#EBF4F6"));
                paint.drawText(QRect(x,y+height,cell,28),Qt::AlignCenter,timeCode(at));
                row["row"]=i/cols;row["column"]=i%cols;
            } else {
                const QString file=QString("frame-%1-%2.png").arg(i+1,3,10,QChar('0')).arg(at);
                if (!image.save(QDir(dest).filePath(file),"PNG")) fail("WRITE_FAILED","无法写入代表帧 "+file);
                row["file"]=QDir(absolute(path)).filePath(file);
            }
        }
        frames.append(row);
    }
    Json result{{"frames",frames},{"count",frames.size()},{"file",s.media.path}};
    if (sheet) {
        if (!canvas.save(dest,ext=="png"?"PNG":"JPEG",ext=="png"?-1:92)) fail("WRITE_FAILED","无法写入缩略图集");
        result["width"]=canvas.width();result["height"]=canvas.height();
    }
    if (!path.isEmpty()) result["output"]=absolute(path);
    return result;
}

Json splitScenes(Context &ctx,const Json &a,const Registry &r) {
    auto &p=ctx.p;
    const auto id=a["id"].toString();
    const int index=clipIndex(p,id);
    const auto clip=p.clips.at(index);
    if (clip.isAudio() || clip.isImage() || clip.isText() || clip.freeze) fail("NO_VIDEO","请指定动态画面片段");
    const bool mark=a["mode"]=="markers";
    if (!mark && p.tracks.at(clip.track).locked) fail("TRACK_LOCKED","所选轨道已锁定");
    if (!QFileInfo(clip.media.path).isFile()) fail("OFFLINE_MEDIA","请重新关联素材");
    // Downstream commands may reference the new IDs, so even a dry-run must
    // compute the same cut points. The session itself is not committed.
    auto options=a;
    options["minSceneMs"]=qMax(p.minimumSourceMs(clip),a["minSceneMs"].toInteger(350));
    const auto boundaries=scenes(ctx,{clip.media,clip.inMs,clip.outMs},options,85);
    const auto start=p.startOf(index);
    QVector<qint64> cuts;
    for (int i=1;i<boundaries.size()-1;++i) {
        auto t=boundaries[i].time;
        cuts<<(start+qRound64((clip.reverse?clip.outMs-t:t-clip.inMs)/clip.speed));
    }
    std::sort(cuts.begin(),cuts.end());
    Array ids{id},times;
    for (const auto t:cuts) times.append(t);
    if (mark) {
        p.markers+=cuts;
        std::sort(p.markers.begin(),p.markers.end());
        p.markers.erase(std::unique(p.markers.begin(),p.markers.end()),p.markers.end());
    } else {
        if (cuts.size()>1024) fail("TOO_LARGE","单次最多分割 1024 处，请提高阈值");
        const auto &split=r.get("clip.split");
        for (int i=int(cuts.size())-1;i>=0;--i) {
            checkStop(ctx);
            ctx.progress(85+15*(int(cuts.size())-1-i)/int(cuts.size()),"分割镜头");
            Json request{{"action","clip.split"},{"id",id},{"time",cuts[i]}};
            if (a.contains("idPrefix")) request["newId"]=a["idPrefix"].toString()+QString::number(i+2);
            const auto result=split.handler(ctx,request);
            ids.insert(1,result["clipId"]);
        }
    }
    return {{"mode",mark?"markers":"split"},{"ids",ids},{"cuts",times},{"count",times.size()}};
}

// Local contrast supplies a compositional bias, not a claim to identify faces.
// Compute the relative centre shift in canvas units on the cropped source.
QPointF focus(const Clip &c,const QImage &img,double ratio) {
    const QRectF crop(c.cropLeft*img.width(),c.cropTop*img.height(),
                      (1-c.cropRight-c.cropLeft)*img.width(),(1-c.cropTop-c.cropBottom)*img.height());
    const auto frame=img.copy(crop.toAlignedRect().intersected(img.rect())).convertToFormat(QImage::Format_Grayscale8);
    if (frame.width()<5 || frame.height()<5) return {};
    const bool wide=ratio>1.;
    const int length=wide?frame.width():frame.height();
    const int keep=qBound(2,qRound(length*(wide?1/ratio:ratio)),length);
    if (keep==length) return {};
    QVector<double> detail(length);
    for (int y=1;y<frame.height()-1;++y) {
        const auto prev=frame.constScanLine(y-1),row=frame.constScanLine(y),next=frame.constScanLine(y+1);
        for (int x=1;x<frame.width()-1;++x)
            detail[wide?x:y]+=qMin(160,qAbs(row[x+1]-row[x-1])+qAbs(next[x]-prev[x]));
    }
    double best=0,offset=0;
    for (int i=0;i<=length-keep;++i) {
        double energy=0;
        for (int x=0;x<keep;++x) energy+=detail[i+x]*(1.-.6*std::pow(2.*x/keep-1,2));
        energy*=1.-.3*std::pow((2.*i+keep-length)/length,2);
        if (energy>best) {best=energy;offset=((length-keep)*.5-i)/keep;}
    }
    offset=qBound(-5.,offset,5.);
    return wide?QPointF(c.flipH?-offset:offset,0):QPointF(0,c.flipV?-offset:offset);
}

Json reframe(Context &ctx,const Json &a) {
    auto &p=ctx.p;
    const auto profile=a["profile"].toString("portrait"),mode=a["mode"].toString("fill");
    const QMap<QString,QSize> formats{{"portrait",{1080,1920}},{"landscape",{1920,1080}},
        {"square",{1080,1080}},{"threeFour",{1080,1440}},{"project",{p.width,p.height}}};
    auto target=formats.value(profile);
    if (a.contains("width") || a.contains("height")) {
        if (!a.contains("width") || !a.contains("height") || a.contains("profile"))
            fail("INVALID_ARGUMENT","请传 profile 或同时指定 width 和 height");
        target=QSize(a["width"].toInt(),a["height"].toInt());
        if (target.width()%2 || target.height()%2) fail("INVALID_SIZE","画布尺寸须为偶数");
    }
    if (a.contains("id") && a.contains("ids")) fail("INVALID_ARGUMENT","id 和 ids 只能指定一个");
    QVector<int> indices;
    if (a.contains("id") || a.contains("ids")) {
        const auto ids=a.contains("id")?Array{a["id"]}:a["ids"].toArray();
        QSet<QString> used;
        for (const auto &v:ids) {
            if (!v.isString() || used.contains(v.toString())) fail("INVALID_ARGUMENT","请输入不重复的片段 ID");
            used.insert(v.toString());
            indices.append(clipIndex(p,v.toString()));
        }
    } else {
        for (int i=0;i<p.clips.size();++i) if (p.clips.at(i).track==0) indices.append(i);
    }
    if (indices.isEmpty()) fail("NO_TARGET","没有可重新构图的片段");
    const bool follow=mode=="follow",detail=follow||mode=="detail";
    if (!follow && a.contains("intervalMs")) fail("INVALID_ARGUMENT","intervalMs 仅适用于 follow");
    p.width=target.width();p.height=target.height();p.blurBackground=mode=="blur";
    Array changed;
    for (int index:indices) {
        checkStop(ctx);
        auto &c=p.clips[index];
        if (p.tracks.at(c.track).locked) fail("TRACK_LOCKED","轨道已锁定 "+trackName(p,c.track));
        if (c.isText() || c.isAudio()) fail("NO_VIDEO","请指定画面片段");
        const double aspect=c.media.width*(1.-c.cropLeft-c.cropRight)/qMax(1.,c.media.height*(1.-c.cropTop-c.cropBottom));
        const double ratio=aspect*p.height/p.width;
        const double scale=(mode=="fit" || mode=="blur")?1.:qMax(ratio,1./ratio);
        if (scale>10.) fail("INVALID_SIZE","填满此画布需要超过 10 倍缩放，请用 fit 或 blur");
        const auto interval=a["intervalMs"].toInteger(800);
        const int samples=follow && !c.isImage() && !c.freeze ?
            int(qBound(qint64(1),(c.duration()+interval-1)/interval,qint64(64))):1;
        QVector<QPointF> path;
        QSet<qint64> keyTimes;
        for (const auto &k:c.keys) keyTimes.insert(k.ms);
        for (int j=0;j<samples;++j) {
            ctx.progress(int((changed.size()*100+j*100/samples)/indices.size()),"画面构图 "+c.id);
            const qint64 local=c.duration()*(2*j+1)/(2*samples);
            const qint64 delta=qBound<qint64>(0,qRound64(local*c.speed),c.outMs-c.inMs-1);
            const qint64 at=c.freeze?c.inMs:c.reverse?c.outMs-1-delta:c.inMs+delta;
            QPointF center;
            if (detail) {
                if (!QFileInfo(c.media.path).isFile()) fail("OFFLINE_MEDIA","请重新关联素材");
                if (!ctx.dry) center=focus(c,frameAt(ctx,c.media,at,192),ratio);
            }
            path<<center;
            if (samples>1) keyTimes.insert(local);
        }
        if (keyTimes.size()>1024) fail("TOO_LARGE","重新构图后超过关键帧上限");
        // Smooth neighbouring samples and interpolate offsets at the original
        // key times as well, preserving volume, rotation and opacity curves.
        auto smoothed=path;
        for (int i=1;i<samples-1;++i) smoothed[i]=.25*path[i-1]+.5*path[i]+.25*path[i+1];
        const auto reference=QPointF(c.x,c.y);
        auto times=keyTimes.values();
        std::sort(times.begin(),times.end());
        QVector<Keyframe> updated;
        for (auto t:times) {
            const double f=qBound(0.,t*double(samples)/c.duration()-.5,double(samples-1));
            const int lo=int(f),hi=qMin(samples-1,lo+1);
            const auto translation=smoothed[lo]*(1-(f-lo))+smoothed[hi]*(f-lo)-reference;
            auto k=c.at(t);
            k.x=qBound(-5.,k.x+translation.x(),5.);
            k.y=qBound(-5.,k.y+translation.y(),5.);
            k.scale=qBound(.01,k.scale*scale/c.scale,10.);
            updated<<k;
        }
        c.keys=updated;
        c.x=smoothed.first().x();c.y=smoothed.first().y();c.scale=scale;
        changed.append(Json{{"id",c.id},{"samples",samples},{"x",c.x},{"y",c.y},{"scale",scale}});
    }
    return {{"width",p.width},{"height",p.height},{"blurBackground",p.blurBackground},
            {"mode",mode},{"clips",changed},{"deferred",ctx.dry && detail}};
}
}
} // namespace cli::analysis

namespace cli {
void registerInsights(Registry &);
void registerAnalysis(Registry &r) {
    using namespace analysis;
    registerInsights(r);
    const Fields range{{"file","string"},{"id","string"},{"start","int[0,604800000]"},{"end","int[1,604800000]"}};
    auto scan=range;
    scan.insert("threshold","number[0.01,100]");scan.insert("minSceneMs","int[1,604800000]");
    r.add("media.scenes","id 或 file，按原素材毫秒 [start,end) 检测镜头，返回 cuts 和 scenes。分数 0–100，阈值默认 10，镜头最短默认 350 毫秒。",scan,sceneList,false);
    auto info=scan;info.insert("scenes","bool");
    r.add("media.analyze","id 或 file，读取媒体编码、帧率、音频、内置章节等。视频默认分析镜头，scenes=false 可跳过。",info,sceneList,false);
    auto score=range;score.insert(Fields{{"threshold","number[0.01,1000]"},{"minDurationMs","int[1,604800000]"},{"fps","int[1,30]"}});
    r.add("media.blurDetect","id 或 file，采样检测模糊区间。默认每秒 4 帧、边缘宽度阈值 8、至少 300 毫秒。无边缘帧记入 unscored，结果需复核。",score,blur,false);
    auto frames=scan;
    frames.insert(Fields{{"times","array"},{"mode","enum(scene|uniform)"},{"count","int[1,96]"}});
    auto images=frames;
    images.insert("output","string");images.insert("maxSize","int[32,3840]");
    r.add("media.keyframes","id 或 file，按镜头中点提取代表画面（非编码 I 帧），默认最多 24 张。mode=uniform 均匀取样，也可传 times 毫秒数组。指定 output 后写入新目录，默认长边 640。",images,representatives,false);
    frames.insert(Fields{{"output","string!"},{"columns","int[1,12]"},{"cellWidth","int[128,640]"}});
    r.add("media.contactSheet","id 或 file，生成带原片时间码的 PNG 或 JPEG 图集，默认均匀取 12 帧、4 列、单格宽 256。可选 mode=scene 或显式 times 数组。",frames,representatives,false);
    r.add("edit.byScenes","按镜头分割指定片段及关联片段，或 mode=markers 仅添加时间线标记。idPrefix 给第二段起的片段编号。",
        {{"id","string!"},{"mode","enum(split|markers)"},{"idPrefix","string"},{"threshold","number[0.01,100]"},{"minSceneMs","int[1,604800000]"}},
        [&r](Context &ctx,const Json &a){return splitScenes(ctx,a,r);});
    r.add("edit.reframe","切换画布并重构 id 或 ids 指定的画面，默认 V1 全部。fill 居中填满，fit 完整显示，blur 模糊背景，detail 按局部对比度构图，follow 最多 64 个采样点动态构图，默认 800 毫秒间隔。",
        {{"id","string"},{"ids","array"},{"profile","enum(portrait|landscape|square|threeFour|project)"},{"width","int[64,4096]"},{"height","int[64,4096]"},
         {"mode","enum(fill|fit|blur|detail|follow)"},{"intervalMs","int[100,60000]"}},reframe);
}
}
