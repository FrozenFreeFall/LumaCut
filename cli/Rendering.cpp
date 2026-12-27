#include "Cli.h"
#include "EditOps.h"
#include "Exporter.h"
#include "MediaReader.h"
#include "Transcribe.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include <functional>

namespace cli {
namespace {
using Args = QJsonObject;
using Params = QMap<QString,QString>;

QString ffmpeg()
{
    const auto path=toolPath("ffmpeg");
    if (path.isEmpty()) fail("MISSING_TOOL","未找到 FFmpeg。");
    return path;
}

void checkCancelled(Context &ctx)
{
    if (ctx.cancelled()) fail("CANCELLED","任务已取消。");
}

void checkInput(Context &ctx,const QString &name)
{
    if (ctx.dry && ctx.planned(name)) return;
    const auto f=QFileInfo(ctx.input(name));
    if (!f.isFile() || !f.isReadable()) fail("MISSING_FILE","无法读取文件 "+name);
}

void checkSources(const Project &p,const ExportOptions &options,const QString &suffix,const QString &target={})
{
    const auto error=Exporter::validateSources(p,options,suffix,target);
    if (!error.isEmpty()) fail("INVALID_SOURCE",error);
}

void selectTrack(Project &p,int lane)
{
    if (p.trackKind(lane)==1) fail("INVALID_TRACK","文字轨没有声音。");
    for (int i=0;i<p.tracks.size();++i) {
        p.tracks[i].fx.remove("solo");
        p.tracks[i].muted=i!=lane;
    }
}

bool audible(const Project &p,qint64 start,qint64 end)
{
    const bool solo=std::any_of(p.tracks.cbegin(),p.tracks.cend(),
        [](const Track &t){return t.fx.value("solo").toBool();});
    const auto times=EditOps::starts(p);
    for (int i=0;i<p.clips.size();++i) {
        const auto &c=p.clips.at(i);
        const auto &track=p.tracks.at(c.track);
        if (!c.media.hasAudio || c.freeze || track.muted || (solo && !track.fx.value("solo").toBool())
            || times[i]>=end || times[i]+c.duration()<=start || track.fx.value("gain",1).toDouble()==0) continue;
        if (c.volume>0 || std::any_of(c.keys.cbegin(),c.keys.cend(),[](const Keyframe &k){return k.volume>0;}))
            return true;
    }
    return false;
}

void setRange(const Project &p,const Args &a,ExportOptions &o)
{
    const bool marked=a["marked"].toBool();
    if (marked && (a.contains("start") || a.contains("end")))
        fail("INVALID_RANGE","marked 与 start/end 不能同时指定。");
    o.startMs=marked ? p.rangeIn : a["start"].toInteger();
    o.endMs=marked ? p.rangeOut : a["end"].toInteger(p.duration());
    if (o.startMs<0 || o.startMs>=o.endMs || o.endMs>p.duration())
        fail("INVALID_RANGE","请指定非空的工程内区间，结束时间不包含在内。");
}

void setSize(const Project &p,const Args &a,ExportOptions &o)
{
    o.width=a["width"].toInt(o.width ? o.width : p.width);
    o.height=a["height"].toInt(o.height ? o.height : p.height);
    o.fps=normalizedFps(a["fps"].toDouble(o.fps ? o.fps : p.fps));
    if ((o.width%2) || (o.height%2)) fail("INVALID_SIZE","画面宽高必须为偶数。");
}

// Run the same renderer as the editor. Keep a local event loop for QProcess
// and the render graph. No GUI, FFmpeg console output or nested CLI requests.
QString render(Context &ctx,const Project &p,const QString &file,const ExportOptions &o,int weight=100)
{
    checkCancelled(ctx);
    const auto exe=ffmpeg();
    QEventLoop loop;
    Exporter job;
    QTimer poll;
    bool ok=false;
    QString info,stage="开始渲染";
    int progress=0;
    QObject::connect(&poll,&QTimer::timeout,&job,[&]{
        if (ctx.cancelled()) job.cancel();
    });
    QObject::connect(&job,&Exporter::status,&loop,[&](const QString &s){
        stage=s;
        ctx.progress(progress,s);
    });
    QObject::connect(&job,&Exporter::progress,&loop,[&](int percent){
        progress=percent*weight/100;
        ctx.progress(progress,stage);
    });
    QObject::connect(&job,&Exporter::finished,&loop,[&](bool success,const QString &message){
        ok=success;
        info=message;
        loop.quit();
    });
    poll.start(100);
    job.start(p,file,exe,o);
    if (job.isRunning()) loop.exec();
    checkCancelled(ctx);
    if (!ok) fail("RENDER_FAILED",info);
    return info;
}

// Drain diagnostics incrementally, including long scans and recognition jobs.
// The executable is chosen by the application or process environment only.
void process(Context &ctx,const QString &dir,const QString &exe,const QStringList &args,
             const std::function<void(const QString &)> &onLine={})
{
    checkCancelled(ctx);
    QProcess child;
    child.setWorkingDirectory(dir);
    child.setStandardInputFile(QProcess::nullDevice());
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(exe,args);
    if (!child.waitForStarted(10000)) fail("TOOL_FAILED",child.errorString());
    QByteArray pending,tail;
    do {
        if (ctx.cancelled()) {
            child.kill();
            child.waitForFinished();
            fail("CANCELLED","任务已取消。");
        }
        child.waitForReadyRead(100);
        const auto chunk=child.readAll();
        tail=(tail+chunk).right(4096);
        if (onLine) {
            pending+=chunk;
            qsizetype n;
            while ((n=pending.indexOf('\n'))>=0) {
                onLine(QString::fromUtf8(pending.left(n)).trimmed());
                pending.remove(0,n+1);
            }
            if (pending.size()>65536) pending=pending.right(65536);
        }
    } while (child.state()!=QProcess::NotRunning);
    if (onLine && !pending.isEmpty()) onLine(QString::fromUtf8(pending).trimmed());
    if (child.exitStatus()!=QProcess::NormalExit || child.exitCode()!=0)
        fail("TOOL_FAILED",QFileInfo(exe).fileName()+" 执行失败\n"+QString::fromUtf8(tail).trimmed());
}

QJsonObject scan(Context &ctx,const QString &file,const Args &a,int from)
{
    const auto content=readMedia(file);
    if (!content.error.isEmpty()) fail("INVALID_MEDIA",content.error);
    const auto &m=content.media;
    if (m.kind==MediaKind::Image) fail("INVALID_MEDIA","质检需要音频或视频。");
    const auto secs=[&](const QString &key,int fallback) {
        return QString::number(a[key].toInt(fallback)/1000.,'f',3);
    };
    QStringList args{"-nostdin","-hide_banner","-nostats","-progress","pipe:1",
                     "-protocol_whitelist","file,pipe","-i",file};
    if (m.kind!=MediaKind::Audio)
        args<<"-map"<<"0:V:0"<<"-vf"<<("blackdetect=d="+secs("blackMs",500)+
              ":pic_th=0.98:pix_th=0.10,freezedetect=n=-60dB:d="+secs("freezeMs",2000));
    if (m.hasAudio)
        args<<"-map"<<"0:a:0"<<"-af"<<("silencedetect=n="+QString::number(a["silenceDb"].toDouble(-50))+
                                        "dB:d="+secs("silenceMs",1000));
    args<<"-f"<<"null"<<"-";
    const QRegularExpression event(R"((black|silence|freeze)_(start|end):\s*(-?[\d.]+(?:[eE][+-]?\d+)?))");
    QMap<QString,qint64> starts;
    QJsonArray findings;
    bool truncated=false;
    auto finish=[&](const QString &type,qint64 end) {
        if (!starts.contains(type)) return;
        const auto start=starts.take(type);
        if (end<=start) return;
        if (findings.size()>=10000) {truncated=true;return;}
        findings.append(QJsonObject{{"type",type},{"start",start},{"end",end},{"durationMs",end-start}});
    };
    ctx.progress(from,"检查黑帧、静音和停帧");
    process(ctx,QFileInfo(file).absolutePath(),ffmpeg(),args,[&](const QString &line){
        if (line.startsWith("out_time_us=")) {
            auto ms=line.mid(12).toLongLong()/1000;
            ctx.progress(from+int(qBound<qint64>(0,ms,m.durationMs)*(100-from)/m.durationMs),"成片检查");
        }
        if (!line.contains("blackdetect") && !line.contains("silencedetect") && !line.contains("freezedetect")) return;
        auto matches=event.globalMatch(line);
        while(matches.hasNext()) {
            const auto hit=matches.next();
            const QString type=hit.captured(1);
            const auto ms=qBound<qint64>(0,qRound64(hit.captured(3).toDouble()*1000),m.durationMs);
            if (hit.captured(2)=="start") starts[type]=ms;
            else finish(type,ms);
        }
    });
    for (const auto &type:starts.keys()) finish(type,m.durationMs);
    ctx.progress(100,"检查完成");
    return {{"findings",findings},{"truncated",truncated},{"durationMs",m.durationMs},
            {"hasAudio",m.hasAudio},{"hasVideo",m.kind!=MediaKind::Audio}};
}

QJsonObject quality(Context &ctx,const Args &a)
{
    ffmpeg();
    if (a.contains("file")) {
        if (a.contains("start") || a.contains("end") || a.contains("marked"))
            fail("INVALID_RANGE","外部成片请检查整个文件，工程检查可以使用时间区间。");
        const auto name=a["file"].toString();
        checkInput(ctx,name);
        if (ctx.dry) return {{"file",name}};
        return scan(ctx,ctx.input(name),a,0);
    }
    ExportOptions o;
    setRange(ctx.p,a,o);
    if (ctx.dry) checkSources(ctx.p,o,"mp4");
    if (ctx.dry) return {{"start",o.startMs},{"end",o.endMs}};
    QTemporaryDir tmp;
    if (!tmp.isValid()) fail("IO_ERROR",tmp.errorString());
    const auto input=tmp.filePath("review.mp4");
    render(ctx,ctx.p,input,o,65);
    auto result=scan(ctx,input,a,65);
    result["timelineOffsetMs"]=o.startMs;
    return result;
}

void drawTitle(QImage &image,const Args &a)
{
    QPainter painter(&image);
    painter.setRenderHints(QPainter::Antialiasing|QPainter::TextAntialiasing);
    const QString title=a["title"].toString().trimmed();
    const auto edge=qMin(image.width(),image.height());
    const auto margin=edge*.04;
    const QRectF area=QRectF(image.rect()).adjusted(margin,margin,-margin,-margin);
    QFont font(a["font"].toString("Microsoft YaHei UI"));
    font.setBold(true);
    font.setPixelSize(a["fontSize"].toInt(qMax(8,edge/10)));
    const int flags=Qt::AlignCenter|Qt::TextWrapAnywhere;
    QRectF text;
    for (;;) {
        painter.setFont(font);
        text=painter.boundingRect(area,flags,title);
        if (text.height()<=area.height() && text.width()<=area.width()) break;
        if (font.pixelSize()<=4) fail("INVALID_TITLE","封面文字过长或画面过小。");
        font.setPixelSize(qMax(4,int(font.pixelSize()*.9)));
    }
    text.moveCenter(QPointF(a["x"].toDouble(.5)*image.width(),a["y"].toDouble(.5)*image.height()));
    text.moveLeft(qBound(area.left(),text.left(),area.right()-text.width()));
    text.moveTop(qBound(area.top(),text.top(),area.bottom()-text.height()));
    if (a["backdrop"].toBool(true)) {
        const auto pad=qMin(margin,font.pixelSize()*.35);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0,0,0,165));
        painter.drawRoundedRect(text.adjusted(-pad,-pad*.5,pad,pad*.5),pad*.5,pad*.5);
    }
    painter.setPen(QColor(0,0,0,165));
    painter.drawText(text.translated(0,font.pixelSize()*.045),flags,title);
    painter.setPen(QColor(a["color"].toString("#ffffff")));
    painter.drawText(text,flags,title);
}

QJsonObject still(Context &ctx,const Args &a)
{
    const auto file=a["output"].toString();
    const auto suffix=QFileInfo(file).suffix().toLower();
    const bool png=suffix=="png";
    if (!png && suffix!="jpg" && suffix!="jpeg") fail("INVALID_FORMAT","快照或封面仅支持 PNG、JPG。");
    ExportOptions o;
    o.startMs=a["time"].toInteger();
    if (o.startMs>=ctx.p.duration()) fail("INVALID_RANGE","截图时间需早于工程结尾。");
    o.alpha=a["alpha"].toBool();
    if (!png && o.alpha) fail("INVALID_FORMAT","透明快照请使用 PNG。");
    setSize(ctx.p,a,o);
    o.endMs=qMin(ctx.p.duration(),o.startMs+qRound64(1000./o.fps));
    checkSources(ctx.p,o,"png",absolute(file));
    if (!QColor(a["color"].toString("#ffffff")).isValid() || a["title"].toString().size()>256)
        fail("INVALID_TITLE","请使用有效颜色和不超过 256 个字符的标题。");
    ffmpeg();
    const auto target=ctx.stage(file);
    if (!ctx.dry) {
        const bool titled=!a["title"].toString().trimmed().isEmpty();
        if (png && !titled) render(ctx,ctx.p,target,o);
        else {
            QTemporaryDir tmp;
            if (!tmp.isValid()) fail("IO_ERROR",tmp.errorString());
            const auto buffer=tmp.filePath("frame.png");
            render(ctx,ctx.p,buffer,o,95);
            QImage image(buffer);
            if (image.isNull()) fail("RENDER_FAILED","无法读取渲染帧。");
            if (titled) drawTitle(image,a);
            checkCancelled(ctx);
            if (!image.save(target,png ? "PNG" : "JPEG",png ? -1 : 95))
                fail("IO_ERROR","封面写入失败。");
            ctx.progress(100,"封面已生成");
        }
    }
    return {{"output",QFileInfo(file).absoluteFilePath()},{"time",o.startMs},{"width",o.width},{"height",o.height}};
}

QJsonObject movie(Context &ctx,const Args &a)
{
    ExportOptions o;
    const auto &p=ctx.p;
    o.preview=a["action"].toString()=="preview";
    setRange(p,a,o);
    const auto profile=a["profile"].toString("project");
    if (profile=="portrait") {o.width=1080;o.height=1920;o.fps=30;o.videoKbps=8000;}
    if (profile=="landscape") {o.width=1920;o.height=1080;o.fps=30;o.videoKbps=12000;}
    if (profile=="4k") {o.width=3840;o.height=2160;o.fps=30;o.videoKbps=35000;}
    if (profile=="gif" || o.preview) {
        const double factor=qMin(1.,(o.preview?960.:640.)/qMax(p.width,p.height));
        o.width=qMax(2,int(p.width*factor/2)*2);
        o.height=qMax(2,int(p.height*factor/2)*2);
        if (!o.preview) o.fps=12;
    }
    setSize(p,a,o);
    QString file=a["output"].toString();
    QString ext=QFileInfo(file).suffix().toLower();
    const auto format=a["format"].toString(o.preview?"mp4":profile=="gif"?"gif":ext);
    if (ext.isEmpty() && !format.isEmpty()) {ext=format;file+="."+format;}
    if (format!=ext || ext.isEmpty() || (profile=="gif" && ext!="gif"))
        fail("INVALID_FORMAT","请让输出文件后缀和格式一致。");
    const bool video=QStringList{"mp4","mkv","mov","webm","gif","png"}.contains(ext);
    const bool audio=QStringList{"mp3","m4a","wav","flac","aac","ogg","opus"}.contains(ext);
    if (!video && !audio) fail("INVALID_FORMAT","不支持的输出格式 "+ext);
    o.sequence=ext=="png";
    o.alpha=a["alpha"].toBool();
    o.encoder=a["encoder"].toString(ext=="webm"?"libvpx-vp9":"libx264");
    o.preset=a["preset"].toString(o.preset);
    o.fallback=a["fallback"].toBool(true);
    o.hardwareDecode=a["hardwareDecode"].toBool();
    o.crf=a["crf"].toInt(o.crf);
    o.videoKbps=a["videoKbps"].toInt(o.videoKbps);
    o.audioKbps=a["audioKbps"].toInt(o.audioKbps);
    o.title=a["title"].toString();
    o.author=a["author"].toString();
    const bool inspect=a["inspect"].toBool();
    if (o.alpha && !o.sequence && ext!="mov") fail("INVALID_FORMAT","透明通道仅支持 MOV 和 PNG 序列。");
    if (o.sequence && inspect) fail("INVALID_FORMAT","图片序列不支持成片检查。");
    if (a.contains("encoder") && (audio || ext=="gif" || o.sequence || o.alpha))
        fail("INVALID_ENCODER","该格式自动选择编码器。");
    if (ext=="webm" && !o.encoder.contains("av1") && o.encoder!="libvpx-vp9")
        fail("INVALID_ENCODER","WebM 需要 VP9 或 AV1。");
    if (ext!="webm" && o.encoder=="libvpx-vp9")
        fail("INVALID_ENCODER","VP9 请使用 WebM 容器。");
    if (o.preview && o.encoder!="libx264" && !o.encoder.contains('_'))
        fail("INVALID_ENCODER","预览请选择 libx264 或硬件编码器。");
    if (a.contains("cover")) {
        const auto cover=a["cover"].toString();
        if (!QStringList{"mp4","m4a","mp3"}.contains(ext)
            || !QStringList{"png","jpg","jpeg"}.contains(QFileInfo(cover).suffix().toLower()))
            fail("INVALID_FORMAT","MP4、M4A、MP3 支持嵌入 PNG 或 JPEG 封面。");
        checkInput(ctx,cover);
        o.cover=ctx.input(cover);
    }
    const auto mode=a["subtitles"].toString("burn");
    if (mode=="external") o.subtitles=ExportOptions::External;
    if (mode=="embed") o.subtitles=ExportOptions::Embed;
    if (mode=="omit") o.subtitles=ExportOptions::Omit;
    if (audio && a.contains("subtitles")) fail("INVALID_FORMAT","音频导出不支持字幕设置。");
    if (o.subtitles==ExportOptions::Embed && (ext=="gif" || o.sequence))
        fail("INVALID_FORMAT","该格式不支持内封字幕。");
    Project source=p;
    if (a.contains("track")) {
        if (!audio) fail("INVALID_FORMAT","仅音频输出支持按轨导出。");
        selectTrack(source,trackIndex(p,a["track"].toString()));
        if (!audible(source,o.startMs,o.endMs)) fail("NO_AUDIO","所选轨道在区间内没有声音。");
    }
    ffmpeg();
    checkSources(source,o,ext,absolute(file));
    const auto target=ctx.stage(file);
    QJsonObject result{{"output",absolute(file)},{"format",ext},{"start",o.startMs},{"end",o.endMs}};
    if (video) {
        result["width"]=o.width;result["height"]=o.height;result["fps"]=o.fps;
    }
    if (o.subtitles==ExportOptions::External) {
        const QFileInfo info(file);
        const auto sidecar=info.absoluteDir().filePath(info.completeBaseName()+".srt");
        const auto staged=ctx.stage(sidecar);
        if (!ctx.dry && staged!=QFileInfo(target).absoluteDir().filePath(QFileInfo(target).completeBaseName()+".srt"))
            fail("IO_ERROR","外挂字幕和成片的暂存目录必须相同。");
        result["sidecar"]=sidecar;
    }
    if (ctx.dry) return result;
    auto message=render(ctx,source,target,o,inspect?80:100);
    result["message"]=message.replace(QDir::toNativeSeparators(target),QDir::toNativeSeparators(absolute(file)));
    if (inspect) result["quality"]=scan(ctx,target,a,80);
    return result;
}

QJsonObject recognize(Context &ctx,const Args &a)
{
    if (ctx.p.tracks.at(3).locked) fail("TRACK_LOCKED","字幕轨道 T1 已锁定。");
    const QDir bundled(QCoreApplication::applicationDirPath()+"/whisper");
#ifdef Q_OS_WIN
    const auto program=bundled.filePath("whisper-cli.exe");
#else
    const auto program=bundled.filePath("whisper-cli");
#endif
    const QFileInfo cli(qEnvironmentVariable("LUMACUT_WHISPER_CLI",program));
    const QFileInfo model(qEnvironmentVariable("LUMACUT_WHISPER_MODEL",bundled.filePath("ggml-tiny.bin")));
    if (!cli.isFile() || !cli.isExecutable() || !model.isFile() || !model.isReadable() || model.size()==0)
        fail("MISSING_TOOL","请在程序旁的 whisper 目录放置 whisper-cli 和 ggml-tiny.bin，或设置 LUMACUT_WHISPER_CLI 和 LUMACUT_WHISPER_MODEL。");
    const auto language=a["language"].toString("auto");
    if (!QRegularExpression("^(auto|[a-z]{2,3})$").match(language).hasMatch())
        fail("INVALID_LANGUAGE","language 请使用 auto 或小写语言代码，如 zh、en。");
    if (int(a.contains("track"))+int(a.contains("clip"))+int(a.contains("file"))>1)
        fail("INVALID_SOURCE","track、clip、file 只能指定一种来源。");
    const auto tool=ffmpeg();
    QString source;
    Project mix=ctx.p;
    ExportOptions options;
    if (a.contains("file")) {
        if (a.value("marked").toBool()) fail("INVALID_RANGE","仅工程音轨支持 marked。");
        const auto file=a["file"].toString();
        checkInput(ctx,file);
        source=ctx.input(file);
        options.startMs=a["start"].toInteger();
        options.endMs=a["end"].toInteger();
        if (ctx.dry && ctx.planned(file)) {
            if (a.contains("end") && options.endMs<=options.startMs) fail("INVALID_RANGE","识别区间为空。");
            ctx.pendingRecognition=true;
            return {{"track","T1"},{"deferred",true}};
        }
        const auto media=readMedia(source);
        if (!media.error.isEmpty() || !media.media.hasAudio) fail("NO_AUDIO","外部文件没有可用音轨。");
        if (!a.contains("end")) options.endMs=media.media.durationMs;
        if (options.endMs<=options.startMs || options.endMs>media.media.durationMs)
            fail("INVALID_RANGE","识别区间超出外部音视频时长。");
    } else {
        setRange(mix,a,options);
        if (a.contains("track")) selectTrack(mix,trackIndex(mix,a["track"].toString()));
        if (a.contains("clip")) {
            const int i=clipIndex(mix,a["clip"].toString());
            const auto &c=ctx.p.clips.at(i);
            const auto start=ctx.p.startOf(i);
            options.startMs=qMax(start,options.startMs);
            options.endMs=qMin(start+c.duration(),options.endMs);
            if (options.startMs>=options.endMs) fail("INVALID_RANGE","片段与识别范围没有交集。");
            selectTrack(mix,c.track);
            for (int j=0;j<mix.clips.size();++j) if (i!=j) mix.clips[j].media.hasAudio=false;
        }
        if (!audible(mix,options.startMs,options.endMs)) fail("NO_AUDIO","选区没有可用的音频。");
        if (ctx.dry) checkSources(mix,options,"wav");
    }
    TranscribeRegion range{options.startMs,options.endMs,a["protectManual"].toBool(true)};
    QJsonObject result{{"track","T1"},{"start",range.start},{"end",range.end}};
    if (ctx.dry) {
        ctx.pendingRecognition=true;
        result["deferred"]=true;
        return result;
    }
    QTemporaryDir tmp;
    if (!tmp.isValid()) fail("IO_ERROR",tmp.errorString());
    QStringList convert{"-nostdin","-v","error","-protocol_whitelist","file,pipe"};
    if (source.isEmpty()) {
        source=tmp.filePath("mix.wav");
        render(ctx,mix,source,options,25);
    } else convert<<"-ss"<<QString::number(range.start/1000.,'f',3);
    convert<<"-i"<<source<<"-t"<<QString::number((range.end-range.start)/1000.,'f',3)
           <<"-map"<<"0:a:0"<<"-vn"<<"-ar"<<"16000"<<"-ac"<<"1"<<"-c:a"<<"pcm_s16le"
           <<"-map_metadata"<<"-1"<<"speech.wav";
    ctx.progress(25,"提取 16 kHz 单声道音频");
    process(ctx,tmp.path(),tool,convert);
    if (QFileInfo(tmp.filePath("speech.wav")).size()<=44) fail("NO_AUDIO","音频内容为空。");
    ctx.progress(30,"本地语音识别");
    QStringList args{"-m",model.absoluteFilePath(),"-f","speech.wav","-l",language,"-pp","-osrt","-of","captions"};
    const bool timed=a["timed"].toBool();
    if (timed) args<<"-ojf"<<"-ml"<<"80";
    const QRegularExpression progress(R"(progress\s*=\s*(\d{1,3})\s*%)");
    process(ctx,tmp.path(),cli.absoluteFilePath(),args,[&](const QString &line){
        const auto match=progress.match(line);
        if (match.hasMatch()) ctx.progress(30+qMin(100,match.captured(1).toInt())*69/100,"本地语音识别");
    });
    QVector<Clip> cues;
    QString error;
    if (!readSrt(tmp.filePath("captions.srt"),cues,error))
        fail("NO_SPEECH","未获得有效字幕。"+error);
    if (timed) attachTranscriptionTimestamps(tmp.filePath("captions.json"),cues);
    for (auto &cue:cues) {
        cue.startMs+=range.start;
        cue.outMs=qMin(cue.outMs,range.end-cue.startMs);
        cue.fx["asr"]=true;
    }
    cues.removeIf([](const Clip &c){return c.outMs<=0;});
    if (cues.isEmpty()) fail("NO_SPEECH","识别结果超出区间。");
    checkCancelled(ctx);
    const int first=replaceTranscription(ctx.p,cues,range);
    QJsonArray ids;
    if (first>=0) for (int i=first;i<ctx.p.clips.size();++i) ids.append(ctx.p.clips.at(i).id);
    result["ids"]=ids;
    result["count"]=ids.size();
    result["protectedCount"]=cues.size()-ids.size();
    ctx.progress(100,"识别完成");
    return result;
}
} // namespace

void registerRendering(Registry &r)
{
    const Params range{{"start","int[0,315360000000]"},{"end","int[1,315360000000]"},{"marked","bool"}};
    const Params dimensions{{"output","string!"},{"width","int[2,8192]"},{"height","int[2,8192]"}};
    Params capture=dimensions;
    capture.insert("time","int[0,315360000000]");
    capture.insert("alpha","bool");
    r.add("snapshot","按时间线毫秒 time 截取当前合成画面。默认 0，输出 PNG 或 JPG，可用 alpha 保留 PNG 透明度。",capture,still,false);
    capture.insert(Params{{"title","string"},{"font","string"},{"fontSize","int[4,1024]"},{"color","string"},
                          {"backdrop","bool"},{"x","number[0,1]"},{"y","number[0,1]"}});
    r.add("cover","截图并排版封面标题。标题中心 x、y 默认 0.5，字号按像素，color 使用 #RRGGBB，默认有半透明底色。",capture,still,false);

    Params video=dimensions;
    video.insert(range);
    video.insert(Params{{"fps","number[1,120]"},{"fallback","bool"},{"hardwareDecode","bool"},{"subtitles","enum(burn|external|embed|omit)"}});
    auto preview=video;
    preview.insert("encoder","enum(libx264|h264_nvenc|h264_qsv|h264_amf|hevc_nvenc|hevc_qsv|hevc_amf|av1_nvenc|av1_qsv|av1_amf)");
    r.add("preview","生成 MP4 预览。默认长边不超过 960，支持 start/end 或 marked=true 使用工程入出点。",preview,movie,false);
    video.insert(Params{
        {"format","enum(mp4|mov|mkv|webm|gif|png|mp3|m4a|aac|flac|wav|ogg|opus)"},
        {"profile","enum(project|portrait|landscape|4k|gif)"},
        {"encoder","enum(libx264|libx265|libsvtav1|libaom-av1|libvpx-vp9|h264_nvenc|h264_qsv|h264_amf|hevc_nvenc|hevc_qsv|hevc_amf|av1_nvenc|av1_qsv|av1_amf)"},
        {"crf","int[0,51]"},{"videoKbps","int[0,1000000]"},{"audioKbps","int[8,512]"},
        {"preset","enum(ultrafast|superfast|veryfast|faster|fast|medium|slow|slower|veryslow)"},
        {"alpha","bool"},{"inspect","bool"},{"title","string"},{"author","string"},{"cover","string"},{"track","string"}});
    r.add("export","输出成片、音频或 .png 序列目录。默认工程规格，format 取文件后缀。profile 选分辨率预设，preset 选编码速度，videoKbps 大于 0 时优先于 crf。默认烧录，external、embed、omit 针对 T1。track 可指定单独音轨。inspect 返回黑帧、静音和停帧区间。",video,movie,false);

    Params check=range;
    check.insert(Params{{"file","string"},{"blackMs","int[1,604800000]"},{"freezeMs","int[1,604800000]"},
                        {"silenceMs","int[1,604800000]"},{"silenceDb","number[-120,0]"}});
    r.add("quality.check","检查 file 成片，或渲染检查工程区间。默认黑帧 500 ms、静音 1000 ms 且低于 -50 dB、停帧 2000 ms。结果以成片或选区起点计时，需人工确认。",check,quality,false);
    Params asr=range;
    asr.insert(Params{{"file","string"},{"track","string"},{"clip","string"},{"language","string"},
                      {"protectManual","bool"},{"timed","bool"}});
    r.add("subtitle.recognize","通过本地 Whisper 识别到 T1。默认混音，或选择 file、track、clip 之一。默认 language=auto、保护手工字幕。timed=true 请求词元高亮。外部文件的选区起点也作为工程字幕起点。",asr,recognize);
}
} // namespace cli
