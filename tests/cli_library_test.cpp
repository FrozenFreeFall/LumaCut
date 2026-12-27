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
#include <QProcess>
#include <QTemporaryDir>
#include <stdexcept>

namespace {
void check(bool ok,const QString &message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}

// Use a new process for every call so results must survive a session reload.
struct Client {
    QString exe;
    QDir cwd;
    QString session;

    QJsonObject call(QStringList args,const QString &error={}) const {
        QProcess child;
        child.setWorkingDirectory(cwd.absolutePath());
        child.setStandardInputFile(QProcess::nullDevice());
        child.start(exe,args<<"--session"<<session<<"--json");
        check(child.waitForStarted(5000),child.errorString());
        if (!child.waitForFinished(30000)) {
            child.kill();
            child.waitForFinished();
            check(false,"Timeout: "+args.join(' '));
        }
        const auto bytes=child.readAllStandardOutput();
        const auto result=QJsonDocument::fromJson(bytes).object();
        const bool success=error.isEmpty();
        check(child.exitStatus()==QProcess::NormalExit && child.exitCode()==(success?0:2) &&
              result["success"].isBool() && result["success"].toBool()==success &&
              (success || result["error"].toObject()["code"]==error),
              args.join(' ')+" expected "+(success?"success":error)+"\n"+QString::fromUtf8(bytes.right(4096))+
              "\n"+QString::fromUtf8(child.readAllStandardError().right(4096)));
        return result["data"].toObject();
    }
};

void writeFile(const QString &path,const QByteArray &data) {
    QFile f(path);
    check(f.open(QIODevice::WriteOnly|QIODevice::NewOnly) && f.write(data)==data.size(),path);
}

void library(const Client &cli) {
    const auto &cwd=cli.cwd;
    check(cwd.mkpath("原片/sub"),"Cannot create media folder");
    const QString first="原片/01 海.png",other="原片/02.png",copy="原片/sub/03.png";
    QImage image(160,90,QImage::Format_RGB32);
    image.fill(Qt::blue);
    check(image.save(cwd.filePath(first)) && QFile::copy(cwd.filePath(first),cwd.filePath(copy)),"Create duplicate");
    image.fill(Qt::red);
    check(image.save(cwd.filePath(other)) && image.scaled(80,46).save(cwd.filePath("wrong-size.png")),"Create images");
    writeFile(cwd.filePath("原片/sub/broken.mp4"),"invalid");
    writeFile(cwd.filePath("原片/ignore.txt"),"not media");

    cli.call({"media.scan","--folder","missing"},"INVALID_PATH");
    cli.call({"media.scan","--folder","原片","--strict"},"INVALID_MEDIA");
    check(cli.call({"inspect","--scope","summary"})["mediaCount"].toInt(-1)==0,"Strict scan left partial imports");
    const auto shallow=cli.call({"media.scan","--folder","原片","--recursive","false","--type","image"});
    const auto ids=shallow["ids"].toArray();
    check(ids.size()==2 && shallow["skipped"].toArray().isEmpty(),"Nonrecursive scan returned unexpected files");
    const auto main=ids.at(0).toString(),unused=ids.at(1).toString();
    const auto full=cli.call({"media.scan","--folder","原片","--sort","name"});
    const auto items=full["items"].toArray(),skipped=full["skipped"].toArray();
    check(items.size()==3 && items.at(0).toObject()["id"]==main && items.at(1).toObject()["id"]==unused &&
          items.at(2).toObject()["folder"]=="sub" && skipped.size()==1 &&
          skipped.at(0).toObject()["file"].toString().endsWith("broken.mp4"),"Nested scan, sort or reuse failed");
    const auto duplicate=items.at(2).toObject()["id"].toString();
    check(cli.call({"media.import","--file",first})["mediaId"]==main,"Reimport duplicated a path");
    cli.call({"media.import","--file",first,"--id","alias"},"DUPLICATE_MEDIA");
    cli.call({"media.import","--file","wrong-size.png","--id",main},"INVALID_ID");
    cli.call({"media.info","--file",first,"--id",main},"INVALID_ARGUMENT");
    cli.call({"media.proxy","--id",main},"INVALID_ARGUMENT");
    const auto groups=cli.call({"media.duplicates"})["groups"].toArray();
    check(groups.size()==1 && groups.first().toArray()==QJsonArray{main,duplicate},"Incorrect duplicate group");
    cli.call({"clip.add","--id","still","--media",main,"--out","1200"});
    cli.call({"media.remove","--id",main},"MEDIA_IN_USE");
    cli.call({"media.update","--id",main,"--tags","海边","--folder","封面","--favorite"});

    const QString moved="新位置.png";
    check(QFile::rename(cwd.filePath(first),cwd.filePath(moved)),"Cannot simulate offline media");
    cli.call({"export","--output","offline.mp4","--dry-run"},"INVALID_SOURCE");
    const auto report=cli.call({"project.check"});
    const auto issues=report["issues"].toArray();
    check(report["ok"]==false && issues.size()==1 && issues.first().toObject()["code"]=="OFFLINE_MEDIA" &&
          issues.first().toObject()["id"]==main,"Wrong offline clip report");
    const auto offline=cli.call({"media.duplicates"});
    check(offline["groups"].toArray().isEmpty() && offline["offline"].toArray()==QJsonArray{main},
          "Offline media was treated as a duplicate");
    cli.call({"media.relink","--id",main,"--file","wrong-size.png"},"MEDIA_MISMATCH");
    cli.call({"media.relink","--id",main,"--file",copy},"MEDIA_MISMATCH");
    check(cli.call({"media.info","--id",main})["online"]==false,"Rejected relink changed media");
    const auto fixed=cli.call({"media.relink","--id",main,"--file",moved});
    check(fixed["id"]==main && fixed["tags"]=="海边" && fixed["folder"]=="封面" &&
          fixed["favorite"]==true && fixed["online"]==true,"Relink lost metadata");
    check(cli.call({"project.check"})["ok"]==true,"Relink did not repair project");
    cli.call({"media.remove","--id",unused});
    cli.call({"media.info","--id",unused},"UNKNOWN_MEDIA");
    check(QFileInfo::exists(cwd.filePath(other)),"Removing library entry deleted source");
    cli.call({"project.save","--file","relinked.lcproj"});
    Project p;
    QString error;
    if (!p.load(cwd.filePath("relinked.lcproj"),error)) check(false,error);
    check(p.library.size()==2 && p.library.last().id==duplicate && p.clips.size()==1 &&
          p.clips.first().media.id==main && p.clips.first().media.favorite &&
          QFileInfo(p.clips.first().media.path)==QFileInfo(cwd.filePath(moved)),"Saved clip still references old file");
}

void guiProject(const Client &cli) {
    Project gui;
    Media m{cli.cwd.filePath("新位置.png"),5000,160,90,false,MediaKind::Image};
    gui.library.append(m);
    Clip c;
    c.media=m;c.id="gui-still";c.outMs=2000;
    gui.clips.append(c);
    QString error;
    const auto path=cli.cwd.filePath("gui.lcproj");
    // Older GUI files have no media ID at all, even when the clip has its own ID.
    auto data=QJsonDocument::fromJson(gui.serialize(path,error)).object();
    check(!data.isEmpty(),error);
    auto row=data["library"].toArray().first().toObject();
    row.remove("id");
    data["library"]=QJsonArray{row};
    writeFile(path,QJsonDocument(data).toJson());
    cli.call({"project.open","--file","gui.lcproj"});
    const auto state=cli.call({"inspect"});
    const auto media=state["media"].toArray(),clips=state["clips"].toArray();
    check(media.size()==1 && clips.size()==1 && !media.first().toObject()["id"].toString().isEmpty() &&
          clips.first().toObject()["media"]==media.first().toObject()["id"] &&
          clips.first().toObject()["id"]=="gui-still","GUI project lost clip or assigned ID");
    const auto assigned=media.first().toObject()["id"].toString();
    cli.call({"media.import","--file","原片/02.png","--id","custom"});
    cli.call({"project.save"});
    Project reopened;
    if (!reopened.load(path,error)) check(false,error);
    check(reopened.library.size()==2 && reopened.clips.size()==1 && reopened.library.first().id==assigned &&
          reopened.library.last().id=="custom" && reopened.clips.first().media.id==assigned,
          "Media IDs not persisted to GUI project");
    Client fresh{cli.exe,cli.cwd,"reopen"};
    fresh.call({"project.open","--file","gui.lcproj"});
    check(fresh.call({"media.info","--id","custom"})["file"].toString().endsWith("02.png"),
          "Custom ID lost on fresh open");
}

void proxy(const Client &cli,const QString &ffmpeg) {
    const auto source=cli.cwd.filePath("test.mp4");
    check(QProcess::execute(ffmpeg,{"-nostdin","-v","error","-f","lavfi","-i","color=blue:s=320x176:r=12:d=1",
                "-c:v","mpeg4",source})==0,"Generate proxy source");
    cli.call({"media.import","--id","video","--file",source});
    cli.call({"media.proxy","--id","video","--divisor","3"},"INVALID_ARGUMENT");
    const QStringList create{"media.proxy","--id","video","--divisor","4"};
    const auto original=readMedia(source);
    check(original.error.isEmpty() && cli.call(create+QStringList{"--dry-run"})["planned"]==true &&
          proxyPath(original.media,4).isEmpty(),"Proxy validation failed or wrote a file");
    const auto file=cli.call(create)["file"].toString();
    const auto info=readMedia(file);
    check(info.error.isEmpty() && info.media.width==80 && info.media.height==44 &&
          QFileInfo(proxyPath(original.media,4))==QFileInfo(file) &&
          cli.call(create)["file"]==file && cli.call({"media.info","--id","video"})["width"]==320,
          "Proxy has wrong size or replaced the source");
}
} // namespace

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        const auto ffmpeg=toolPath("ffmpeg");
        if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
        QTemporaryDir tmp;
        check(tmp.isValid(),tmp.errorString());
        qputenv("LUMACUT_CLI_HOME",tmp.filePath("state").toLocal8Bit());
        qputenv("LUMACUT_CACHE_DIR",tmp.filePath("cache").toLocal8Bit());
        auto exe=QCoreApplication::applicationDirPath()+"/LumaCut-CLI";
#ifdef Q_OS_WIN
        exe+=".exe";
#endif
        const QDir cwd(tmp.path());
        library({exe,cwd,"library"});
        guiProject({exe,cwd,"gui"});
        proxy({exe,cwd,"proxy"},ffmpeg);
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        return 1;
    }
}
