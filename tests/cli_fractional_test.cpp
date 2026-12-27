#include "MediaReader.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#define CHECK(x) do {if(!(x)) {qCritical()<<__LINE__<<#x;return 1;}} while(0)
using Obj=QJsonObject;
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto ff=toolPath("ffmpeg"),probe=toolPath("ffprobe");
    if(ff.isEmpty()||probe.isEmpty()) return 77;
    qputenv("LUMACUT_CLI_HOME",dir.path().toUtf8());
    const auto input=dir.filePath("source.mp4");
    CHECK(QProcess::execute(ff,{"-hide_banner","-loglevel","error","-nostdin","-f","lavfi","-i","testsrc2=s=320x180:r=30:d=2",
           "-f","lavfi","-i","anullsrc=r=48000:cl=stereo:d=2","-c:v","libx264","-preset","ultrafast","-c:a","aac",input})==0);
    auto run=[&](QStringList args) {
        QProcess proc;
        proc.start(app.applicationDirPath()+"/LumaCut-CLI",args);
        if(!proc.waitForFinished(45000)) return Obj{};
        const auto out=QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        if(!out["success"].toBool()) qWarning()<<out<<proc.readAllStandardError();
        return out["data"].toObject();
    };
    CHECK(!run({"project.create","--width","320","--height","180"}).isEmpty());
    CHECK(!run({"media.import","--file",input,"--id","cam"}).isEmpty());
    CHECK(!run({"checkpoint","--name","base"}).isEmpty());
    CHECK(!run({"clip.add","--media","cam","--id","cam1"}).isEmpty());
    CHECK(run({"edit.diff","--checkpoint","base"})["added"].toArray().size()==1);
    CHECK(run({"inspect"})["clipCount"]==1);
    for(auto pair:QList<QPair<QString,QString>>{{"29.97","30000/1001"},{"23.976","24000/1001"}}) {
        const auto path=dir.filePath(pair.first+".mp4");
        CHECK(!run({"export","--output",path,"--fps",pair.first,"--hardwareDecode","true","--preset","ultrafast"}).isEmpty());
        QProcess check;
        check.start(probe,{"-v","error","-select_streams","v:0","-show_entries","stream=avg_frame_rate,duration","-of","json",path});
        CHECK(check.waitForFinished());
        const auto result=QJsonDocument::fromJson(check.readAllStandardOutput()).object()["streams"].toArray();
        CHECK(result.size()==1);
        const auto stream=result[0].toObject();
        qInfo()<<stream;
        CHECK(stream["avg_frame_rate"]==pair.second);
        CHECK(qAbs(stream["duration"].toString().toDouble()-2.)<0.05);
    }
    return 0;
}
