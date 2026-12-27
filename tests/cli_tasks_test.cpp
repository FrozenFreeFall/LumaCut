#include "MediaReader.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QTemporaryDir>
#include <stdexcept>

namespace {
void check(bool ok,const QString &message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}

QByteArray run(const QString &tool,const QStringList &args,const QDir &cwd) {
    QProcess child;
    child.setWorkingDirectory(cwd.absolutePath());
    child.setStandardInputFile(QProcess::nullDevice());
    child.start(tool,args);
    check(child.waitForStarted(5000),tool+" "+child.errorString());
    if (!child.waitForFinished(60000)) {
        child.kill();
        child.waitForFinished();
        check(false,"Timed out: "+tool+" "+args.join(' '));
    }
    const auto bytes=child.readAllStandardOutput();
    const auto diagnostics=child.readAllStandardError();
    check(child.exitStatus()==QProcess::NormalExit && !child.exitCode(),
          tool+" "+args.join(' ')+"\n"+QString::fromUtf8(bytes.right(4096))+"\n"+QString::fromUtf8(diagnostics.right(4096)));
    return bytes;
}

QJsonObject response(const QByteArray &bytes) {
    const auto obj=QJsonDocument::fromJson(bytes).object();
    check(obj.value("success").toBool(),"Expected a single successful JSON response: "+QString::fromUtf8(bytes.left(4096)));
    return obj;
}

const Clip &clip(const Project &p,const char *id) {
    for (const auto &c:p.clips) if (c.id==id) return c;
    throw std::runtime_error(std::string("Missing clip ")+id);
}

void verifyEditing(const Project &p) {
    check(p.mainDuration()==5600 && p.duration()==5600 && p.markers==QVector<qint64>{1800},
          "Unexpected timeline duration or retimed marker");
    check(p.tracks.size()==10 && p.trackKind(9)==0 && p.tracks.at(9).order==1 &&
          p.tracks.at(5).fx.value("pan").toDouble()==-.5,"Incorrect track order or mixer settings");
    const auto &overlay=clip(p,"overlay");
    check(overlay.track==9 && overlay.startMs==1800 && overlay.compoundId.isEmpty() &&
          overlay.groupId.isEmpty() && overlay.linkId.isEmpty(),"Incorrect grouped overlay position or membership");
    const auto &video=clip(p,"left"),&voice=clip(p,"voice");
    check(video.inMs==200 && video.outMs==1200 && video.volume==0 && voice.track==5 &&
          voice.duration()==1000 && !video.linkId.isEmpty() && video.linkId==voice.linkId,
          "Detached audio did not follow split");
    const auto &right=clip(p,"right");
    check(right.speed==2 && right.reverse && right.inMs==1000 && right.duration()==1000,
          "Retiming or source replacement lost");
    int parts=0;
    for (const auto &c:p.clips) if (c.track==1) ++parts;
    check(parts==6 && clip(p,"copy").startMs==0,"Speed curve or gap closing failed");
    QMap<qint64,qint64> ranges;
    for (const auto &c:p.clips) if (c.track==2) ranges.insert(c.startMs,c.duration());
    check(ranges==QMap<qint64,qint64>{{100,300},{400,400},{800,200},{1000,500}} &&
          clip(p,"inserted").inMs==200 && clip(p,"patch").startMs==400,
          "Insert and overwrite did not preserve adjacent source ranges");
}

void verifyEffects(const Project &p,const QString &srt) {
    const auto &first=clip(p,"first"),&second=clip(p,"second");
    check(first.cropLeft==.05 && first.flipH && first.keys.size()==2 &&
          first.keys.last().easing.startsWith("cubic:"),"Transform or keyframes lost");
    check(second.contrast==1.1 && second.keys.isEmpty() && second.transition=="cross" &&
          second.transitionMs==240,"Attribute paste or transition failed");
    const auto &audio=clip(p,"b");
    check(audio.startMs==1200 && audio.fadeInMs==300 && audio.volume==.7 && audio.denoise,
          "Audio crossfade or effects failed");
    const auto &cue=clip(p,"cue");
    check(cue.startMs==100 && cue.duration()==1600 && cue.caption=="欢迎体验\nWelcome" &&
          cue.fontSize==54,"Wrong bilingual subtitle or timing");
    check(clip(p,"pointer").keys.size()==2 && clip(p,"look").fx.value("adjustment").toBool(),
          "Shape tracking or adjustment layer failed");
    QString error;
    QVector<Clip> cues;
    check(readSrt(srt,cues,error) && cues.size()==1 && cues.first().caption=="Welcome" &&
          p.subtitleRows(9).size()==1, "Unexpected T2 export or T3 import");
}

void verifyRendering(const QDir &cwd,const QMap<QString,QString> &files,const QJsonObject &reply) {
    auto file=[&](const QString &key){return cwd.filePath(files.value(key));};
    const QImage frame(file("$PNG")),cover(file("$COVER"));
    check(frame.size()==QSize(320,180) && cover.size()==frame.size() && frame!=cover,
          "Missing frame or title overlay");
    const auto preview=readMedia(file("$PREVIEW"));
    check(preview.error.isEmpty() && preview.media.width==160 && preview.media.height==90 &&
          qAbs(preview.media.durationMs-1000)<60 && preview.media.hasAudio,"Incorrect preview range or size");
    const auto movie=readMedia(file("$MP4"));
    check(movie.error.isEmpty() && movie.media.width==320 && movie.media.height==180 &&
          movie.media.hasAudio && qAbs(movie.media.durationMs-4000)<60, "Incorrect movie streams");
    const auto meta=run(toolPath("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",file("$MP4")},cwd);
    const auto doc=QJsonDocument::fromJson(meta).object();
    bool attached=false;
    for (const auto &stream:doc["streams"].toArray()) {
        if (stream.toObject()["disposition"].toObject()["attached_pic"].toInt()==1) attached=true;
    }
    check(attached && doc["format"].toObject()["tags"].toObject()["title"].toString()=="留白测试",
          "MP4 cover or title metadata missing");
    const auto samples=run(toolPath("ffmpeg"),{"-nostdin","-v","error","-i",file("$WAV"),
                           "-ar","8000","-ac","1","-f","s16le","pipe:1"},cwd);
    check(samples.size()==16000 && samples.count('\0')<12000,"WAV stem missing audio or wrong duration");
    QStringList detected;
    for (const auto &entry:reply["data"].toObject()["results"].toArray()) {
        const auto result=entry.toObject();
        if (result["action"].toString()!="quality.check") continue;
        for (const auto &item:result["data"].toObject()["findings"].toArray()) {
            const auto span=item.toObject();
            if (qAbs(span["start"].toInteger()-1000)<150 && qAbs(span["end"].toInteger()-2000)<150)
                detected<<span["type"].toString();
        }
    }
    check(detected.contains("black") && detected.contains("silence"),
          "Quality check did not find the one-second black and silent segment");
}

void fixture(const QString &name,const QDir &cwd,const QString &exe,const QString &source) {
    QFile input(QDir(QStringLiteral(LUMA_TEST_ROOT)).filePath("cli_"+name+".json"));
    check(input.open(QIODevice::ReadOnly),input.fileName());
    QByteArray data=input.readAll();
    // Keep the task paths relative, including spaces and non-ASCII names.
    data.replace("$VIDEO",source.toUtf8());
    const QMap<QString,QString> paths{{"$PROJECT",name+".lcproj"},{"$SRT","英文字幕.srt"},{"$PNG","快照.png"},
        {"$COVER","片头 封面.png"},{"$PREVIEW","预览.mp4"},{"$MP4","成片.mp4"},{"$WAV","主轨.wav"}};
    QStringList outputs;
    for (auto it=paths.cbegin();it!=paths.cend();++it) {
        if (!data.contains(it.key().toUtf8())) continue;
        data.replace(it.key().toUtf8(),it.value().toUtf8());
        outputs<<cwd.filePath(it.value());
    }
    check(!outputs.isEmpty() && !data.contains('$'),"Unresolved fixture placeholder in "+name);
    const auto taskName=name+" 任务.json";
    QFile task(cwd.filePath(taskName));
    check(task.open(QIODevice::WriteOnly|QIODevice::NewOnly) && task.write(data)==data.size(),task.errorString());
    task.close();
    response(run(exe,{"validate","--file",taskName},cwd));
    for (const auto &path:outputs) check(!QFileInfo::exists(path),"Validation wrote output "+path);
    const auto reply=response(run(exe,{"run","--file",taskName},cwd));
    check(reply["data"].toObject()["results"].toArray().size()==
          QJsonDocument::fromJson(data).object()["actions"].toArray().size(),"Missing action responses");
    for (const auto &path:outputs) check(QFileInfo(path).size()>0,"Missing output "+path);
    if (name=="rendering") return verifyRendering(cwd,paths,reply);
    Project p;
    QString error;
    if (!p.load(cwd.filePath(paths.value("$PROJECT")),error)) check(false,name+" "+error);
    check(p.width==320 && p.height==180 && p.fps==25 && p.library.size()==1 &&
          QFileInfo(p.library.first().path)==QFileInfo(cwd.filePath(source)), "Saved project did not round-trip");
    if (name=="editing") verifyEditing(p);
    else verifyEffects(p,cwd.filePath(paths.value("$SRT")));
}
} // namespace

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        QTemporaryDir tmp;
        check(tmp.isValid(),tmp.errorString());
        const QDir cwd(tmp.path());
        qputenv("LUMACUT_CLI_HOME",tmp.filePath("state").toLocal8Bit());
        qputenv("LUMACUT_CACHE_DIR",tmp.filePath("cache").toLocal8Bit());
        const auto ffmpeg=toolPath("ffmpeg");
        if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty() ||
            !run(ffmpeg,{"-nostdin","-hide_banner","-encoders"},cwd).contains(" libx264 ")) return 77;
        auto exe=QCoreApplication::applicationDirPath()+"/LumaCut-CLI";
#ifdef Q_OS_WIN
        exe+=".exe";
#endif
        check(QFileInfo::exists(exe),"Missing "+exe);
        const QString source="素材 01.mp4";
        run(ffmpeg,{"-nostdin","-v","error","-f","lavfi","-i","testsrc2=size=320x180:rate=25:d=4",
            "-f","lavfi","-i","sine=frequency=440:duration=4",
            "-vf","drawbox=t=fill:color=black:enable='between(t,1,2)'","-af","volume=0:enable='between(t,1,2)'",
            "-c:v","libx264","-preset","ultrafast","-c:a","aac",source},cwd);
        for (const auto *name:{"editing","effects","rendering"}) fixture(name,cwd,exe,source);
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        return 1;
    }
}
