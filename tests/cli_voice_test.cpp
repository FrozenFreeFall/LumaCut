#include "MediaReader.h"
#include "Types.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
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
QJsonArray run(const QByteArray &actions,bool dry=false,const QString &expected={}) {
    QProcess child;
    QStringList args{"run","--file","-"};
    if (dry) args<<"--dry-run";
    child.start(QCoreApplication::applicationDirPath()+"/LumaCut-CLI",args);
    check(child.waitForStarted(),child.errorString());
    child.write(QByteArray("{\"actions\":[")+actions+"]}");
    child.closeWriteChannel();
    check(child.waitForFinished(50000),"CLI timeout");
    const auto bytes=child.readAllStandardOutput();
    const auto o=QJsonDocument::fromJson(bytes).object();
    check(!o.isEmpty() && o["success"].toBool()==expected.isEmpty() && o["error"].toObject()["code"].toString()==expected,
          QString::fromUtf8(bytes.left(1200))+QString::fromUtf8(child.readAllStandardError().right(500)));
    return o["data"].toObject()["results"].toArray();
}
QJsonObject result(const QJsonArray &steps,int i) {return steps.at(i).toObject()["data"].toObject();}
void exercise() {
    auto steps=run(R"(
        {"action":"project.create"},
        {"action":"media.import","file":"tone.wav","id":"m1"},
        {"action":"clip.add","media":"m1","id":"a","track":"A1"},
        {"action":"subtitle.add","id":"s1","text":"今天，天气好","start":450,"end":1650},
        {"action":"subtitle.add","id":"s2","text":"今天，天气好","start":1800,"end":4100},
        {"action":"audio.measure","id":"a"},
        {"action":"voice.list"}
    )");
    check(result(steps,5)["inputLufs"].toDouble()<-10 && result(steps,5)["inputPeakDbtp"].toDouble()<-10,
          "source loudness");
    const auto cues=run(R"(
        {"action":"subtitle.proofread","dictionary":{"今天":"今日","今":"本","今日":"昨日"},"limit":4},
        {"action":"subtitle.dictionary","dictionary":{"今天":"今日","今":"本","今日":"昨日"}},
        {"action":"subtitle.highlight","words":["今日"]},
        {"action":"subtitle.highlight","id":"s1","glyphMs":[0,200,400,450,600,880]},
        {"action":"media.transcript","glyphs":true}
    )",true);
    check(result(cues,0)["dictionaryMatches"]==2 && result(cues,0)["issues"].toArray().last().toObject()
          ["issues"].toArray().contains("duplicate"),"proofreading");
    check(result(cues,1)["count"]==2 && result(cues,2)["count"]==2 && result(cues,3)["timed"]==1,
          "dictionary or progressive highlight");
    const auto cue=result(cues,4)["cues"].toArray().first().toObject();
    check(cue["text"]=="今日，天气好" && cue["timed"]==true &&
          cue["glyphs"].toArray().last().toObject()["start"]==1330,"timestamps or dictionary match order");
    run(R"({"action":"subtitle.highlight","id":"s1","glyphMs":[2,1]})",true,"INVALID_ARGUMENT");
    QFile table("translations.json");
    check(table.open(QIODevice::WriteOnly) && table.write(R"({"今天，天气好":"Sunny today."})")>0,"translation fixture");
    table.close();
    const auto translations=run(R"(
        {"action":"subtitle.add","id":"s3","text":"待翻译","start":4300,"end":5100},
        {"action":"subtitle.translate","file":"translations.json"},
        {"action":"subtitle.translate","table":{"今天，天气好":"Sunny today."}},
        {"action":"subtitle.translate","table":{"今天，天气好":"Different."}},
        {"action":"media.transcript","track":"T2"}
    )",true);
    const auto translated=result(translations,4)["cues"].toArray();
    check(result(translations,1)["created"]==2 && result(translations,1)["unmatched"].toArray().size()==1 &&
          result(translations,2)["created"]==0 && result(translations,2)["count"]==2 &&
          result(translations,3)["unmatched"].toArray().first().toObject()["reason"]=="occupied" &&
          translated.size()==2 && translated.first().toObject()["start"]==450 &&
          translated.last().toObject()["end"]==4100 && translated.first().toObject()["text"]=="Sunny today.",
          "translation matching, reuse, conflict or timing");
    if (result(steps,6)["count"].toInt()>0) {
        run(R"({"action":"voice.speak","text":"你好","output":"voice.wav"})",true);
        check(!QFile::exists("voice.wav"),"voice dry run");
    }
    run(R"({"action":"voice.dub","clips":["a"],"output":"bad.wav"})",true,"INVALID_ARGUMENT");
    run(R"({"action":"audio.process","id":"a","output":"dry.wav","normalize":true})",true);
    check(!QFile::exists("dry.wav"),"audio dry run");
    run(R"(
        {"action":"voice.dub","clips":["a","a"],"output":"aligned.wav"},
        {"action":"audio.process","id":"a","output":"new.wav","normalize":true,"lufs":-16,"peak":-1.5},
        {"action":"audio.process","id":"a","output":"enhanced.wav","enhance":true,"denoise":true},
        {"action":"audio.separate","id":"a","output":"mono.wav","channel":"center"},
        {"action":"audio.separate","id":"a","output":"side.wav","channel":"side"}
    )");
    QFile aligned("aligned.wav");
    check(aligned.open(QIODevice::ReadOnly),"no aligned voice");
    const auto pcm=aligned.readAll().mid(44);
    check(pcm.size()==4100*32 && pcm.left(450*32)==QByteArray(450*32,0) &&
          pcm.mid(450*32,900*32)!=QByteArray(900*32,0) && pcm.mid(1650*32,150*32)==QByteArray(150*32,0) &&
          pcm.mid(1800*32,900*32)!=QByteArray(900*32,0),"cue alignment, time compression or silence");
    for (const auto name:{"new.wav","enhanced.wav","mono.wav","side.wav"})
        check(readMedia(QFileInfo(name).absoluteFilePath()).media.hasAudio,QString("bad wave ")+name);
    const auto normalized=run(R"(
        {"action":"media.import","file":"new.wav","id":"processed"},
        {"action":"clip.add","media":"processed","id":"b","track":"A2","start":500},
        {"action":"audio.measure","id":"b"},
        {"action":"edit.syncAudio","target":"b","reference":"a"}
    )");
    check(qAbs(result(normalized,2)["inputLufs"].toDouble()+16)<1.2,"measured normalized LUFS");
    check(result(normalized,3)["start"].toInteger(-1)==0,"waveform sync");
    const auto groups=run(R"(
        {"action":"subtitle.speakers","speakers":{"A1":"甲","A2":"乙"},"marginDb":2},
        {"action":"clip.add","media":"m1","id":"same","track":"A3","start":0},
        {"action":"subtitle.speakers","speakers":{"A1":"甲","A3":"丙"}}
    )",true);
    check(result(groups,0)["assignments"].toArray().first().toObject()["speaker"]=="乙" &&
          result(groups,2)["unassigned"]==2,"speaker assignment or ambiguity guard");
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const auto ffmpeg=toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    QTemporaryDir temp;
    const auto saved=QDir::currentPath();
    if (!temp.isValid() || !QDir::setCurrent(temp.path())) return 1;
    qputenv("LUMACUT_CLI_HOME",temp.filePath("state").toUtf8());
    qputenv("LUMACUT_CACHE_DIR",temp.filePath("cache").toUtf8());
    int status=0;
    try {
        check(QProcess::execute(ffmpeg,{"-v","error","-f","lavfi","-i","sine=frequency=450:duration=2",
            "-af","volume=0:enable='between(t,0.6,0.9)'","-ac","2","tone.wav"})==0,"fixture");
        exercise();
    } catch(const std::exception &e) {qCritical()<<e.what();status=1;}
    QDir::setCurrent(saved);
    return status;
}
