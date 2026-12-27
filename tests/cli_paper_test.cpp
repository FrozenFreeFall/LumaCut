#include "MediaReader.h"
#include "Types.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <stdexcept>

namespace {
void check(bool ok,const QString &why) {
    if (!ok) throw std::runtime_error(why.toStdString());
}
QJsonObject run(const QByteArray &actions,bool dry=false,const QString &error={}) {
    QProcess child;
    QStringList args{"run","--file","-"};
    if (dry) args<<"--dry-run";
    child.start(QCoreApplication::applicationDirPath()+"/LumaCut-CLI",args);
    check(child.waitForStarted(),child.errorString());
    child.write(QByteArray("{\"actions\":[")+actions+"]}");
    child.closeWriteChannel();
    check(child.waitForFinished(40000),"CLI timeout");
    const auto bytes=child.readAllStandardOutput();
    const auto o=QJsonDocument::fromJson(bytes).object();
    check(!o.isEmpty() && o["success"].toBool()==error.isEmpty() && o["error"].toObject()["code"].toString()==error,
          QString::fromUtf8(bytes.left(1200))+QString::fromUtf8(child.readAllStandardError().right(500)));
    return o["data"].toObject()["results"].toArray().last().toObject()["data"].toObject();
}
void paper() {
    const auto report=run(R"(
        {"action":"project.create"},
        {"action":"media.import","file":"source.mp4","id":"m1"},
        {"action":"clip.add","media":"m1","id":"v1","out":4000},
        {"action":"subtitle.add","id":"s1","text":"你好，嗯，世界","end":3500},
        {"action":"subtitle.add","id":"s2","text":"下一句","start":3500,"end":4000},
        {"action":"subtitle.add","id":"fixed","text":"固定","track":"T2","start":3500,"end":4000},
        {"action":"track.update","track":"T2","locked":true},
        {"action":"media.transcript","glyphs":true}
    )");
    auto ranges=report["ranges"].toArray();
    check(report["count"]==2 && ranges.size()==1 && report["estimatedRemovalMs"]==1000,"filler timing");
    auto planned=QJsonDocument(ranges).toJson(QJsonDocument::Compact);
    const auto dry=run(R"({"action":"edit.applyPlan","ranges":)"+planned+"}",true);
    check(dry["removedMs"]==1000 && dry["shortenedMs"]==0 && dry["afterMs"]==4000,"plan preview");
    const auto silences=run(R"({"action":"media.silence","id":"v1"})");
    check(silences["count"]==1 && qAbs(silences["estimatedRemovalMs"].toInt()-800)<60,"silence analysis");
    const auto speech=run(R"({"action":"edit.removeSilence","id":"v1"})",true);
    check(speech["removedMs"]==silences["estimatedRemovalMs"],"silence edit");
    check(run(R"({"action":"media.beats","id":"v1"})")["count"].toInt()>=2,"onsets");
    check(run(R"({"action":"edit.byBeats","beats":[1000,2000]})",true)["count"]==2,"beat cuts");
    check(run(R"({"action":"edit.byBeats","beats":[4500,5000],"media":["m1","m1"]})",true)["count"]==2,
          "beat montage");
    check(run(R"({"action":"edit.byTranscript","cuts":[{"id":"s1","keep":"你好，世界"}]})",true)["removedMs"]==1000,
          "subsequence");
    run(R"({"action":"edit.byTranscript","cuts":[{"id":"s1","keep":"新词"}]})",true,"INVALID_ARGUMENT");
    run(R"({"action":"edit.byTranscript","ids":["fixed"],"track":"T2"})",true,"TRACK_LOCKED");
    run(R"({"action":"track.update","track":"V1","locked":true},{"action":"edit.removeFillers"})",true,"INVALID_PLAN");
    run(R"({"action":"edit.removeFillers"},{"action":"project.saveAs","file":"trim.lcproj"})");
    Project p;QString message;
    check(p.load("trim.lcproj",message),message);
    const auto rows=p.subtitleRows(3);
    check(rows.size()==2 && p.mainDuration()==3000 && p.duration()==4000,"ripple or lock");
    const auto &cue=p.clips.at(rows.first().second);
    check(cue.caption=="你好，世界" && cue.duration()==2500 && rows.last().first==2500,"retimed text");
    run(R"({"action":"edit.applyPlan","ranges":)"+planned+"}",true,"INVALID_PLAN");
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const auto ffmpeg=toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    QTemporaryDir temp;
    auto saved=QDir::currentPath();
    if (!temp.isValid() || !QDir::setCurrent(temp.path())) return 1;
    qputenv("LUMACUT_CLI_HOME",temp.filePath("state").toUtf8());
    qputenv("LUMACUT_CACHE_DIR",temp.filePath("cache").toUtf8());
    int result=0;
    try {
        check(QProcess::execute(ffmpeg,{"-v","error","-f","lavfi","-i","testsrc2=s=160x90:r=25:d=4",
            "-f","lavfi","-i","sine=frequency=450:duration=4","-af","volume=0:enable='between(t,1,2)'",
            "-c:v","mpeg4","-c:a","aac","source.mp4"})==0,"fixture");
        paper();
    } catch(const std::exception &e) {qCritical()<<e.what();result=1;}
    QDir::setCurrent(saved);
    return result;
}
