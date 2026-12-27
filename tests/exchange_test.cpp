#include "Cli.h"
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QDebug>

namespace {
void put(QString file,QByteArray bytes) {
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes)!=bytes.size()) qFatal("fixture write failed");
}
void require(bool condition,int line) {
    if (!condition) qFatal("exchange test failed at line %d",line);
}
#define CHECK(x) require((x),__LINE__)
}
int main(int argc,char **argv) {
    QGuiApplication app(argc,argv);
    QTemporaryDir temp;
    const auto cwd=QDir::currentPath();
    CHECK(temp.isValid() && QDir::setCurrent(temp.path()));
    qputenv("LUMACUT_CLI_HOME",temp.path().toUtf8());
    try {
        cli::Registry registry;
        auto call=[&](QJsonObject request,bool dry=false) {return cli::execute(registry,request,"exchange",dry);};
        auto rejects=[&](QString file,QString expected="INVALID_EXCHANGE") {
            try {call({{"action","exchange.import"},{"file",file}});return false;}
            catch (const cli::Error &e) {return e.code==expected;}
        };
        Project source;
        source.fps=25;source.width=640;source.height=360;
        Media media{QDir::current().absoluteFilePath("缺失素材 & scene #1.mp4"),6000,640,360,true,MediaKind::Video};
        media.id="m1";media.audioStreams=1;
        source.library.append(media);
        for (int i=0;i<3;++i) {
            Clip c;c.media=media;c.inMs=800+i*1000;c.outMs=c.inMs+1000;
            if (i==2) {c.track=5;c.startMs=400;c.audioLane=true;}
            source.clips.append(c);
        }
        QString error;
        CHECK(source.save("original.lcproj",error));
        for (const auto &ext:QStringList{"otio","edl","fcpxml"}) {
            const auto file="sample."+ext;
            call({{"action","project.open"},{"file","original.lcproj"}});
            const QJsonObject cmd{{"action","exchange.export"},{"output",file}};
            const int count=ext=="otio"?3:2;
            CHECK(call(cmd,true)["clips"]==count && !QFile::exists(file));
            auto result=call(cmd);
            CHECK(result["clips"]==count && QFile::exists(file));
            result=call({{"action","exchange.import"},{"file",file}});
            CHECK(!result["warnings"].toArray().isEmpty() && result["durationMs"]==2000 && result["fps"]==25);
            const auto path=ext+".lcproj";
            call({{"action","project.saveAs"},{"file",path}});
            Project restored;
            CHECK(restored.load(path,error));
            CHECK(restored.clips.size()==count && restored.library.size()==1);
            CHECK(restored.library.first().path==media.path && restored.clips.at(1).inMs==1800);
            CHECK(restored.library.first().estimated && restored.clips.first().media.estimated);
            CHECK(restored.clips.at(0).duration()==1000 && restored.startOf(1)==1000);
            if (ext=="otio") CHECK(restored.clips.at(2).isAudio() && restored.startOf(2)==400);
        }
        put("broken.edl","FCM: DROP FRAME\n001  AX V C 00:00:00:00 00:00:01:00 00:00:00:00 00:00:01:00");
        CHECK(rejects("broken.edl"));
        put("malicious.fcpxml",R"(<!DOCTYPE fcpxml [<!ENTITY x SYSTEM "file:///untrusted">]><fcpxml>&x;</fcpxml>)");
        CHECK(rejects("malicious.fcpxml"));
        put("remote.edl","001 AX V C 00:00:00:00 00:00:01:00 00:00:00:00 00:00:01:00\n* SOURCE FILE: https://example.invalid/a.mp4");
        CHECK(rejects("remote.edl"));
        put("gaps.edl","TITLE: Example\nFCM: NON-DROP FRAME\n"
            "001 AX V C 00:00:00:00 00:00:01:00 01:00:00:00 01:00:01:00\n* FROM CLIP NAME: sample.mov\n"
            "002 AX V C 00:00:00:00 00:00:01:00 01:00:02:00 01:00:03:00\n* FROM CLIP NAME: sample.mov\n");
        auto result=call({{"action","exchange.import"},{"file","gaps.edl"},{"fps",30}});
        CHECK(result["durationMs"]==3000);
        call({{"action","project.saveAs"},{"file","gaps.lcproj"}});
        Project gaps;
        CHECK(gaps.load("gaps.lcproj",error) && gaps.clips.at(0).track==1 && gaps.startOf(1)==2000);
    } catch (const cli::Error &e) {
        qCritical()<<e.code<<e.message<<e.action;
        return 1;
    }
    QDir::setCurrent(cwd);
    return 0;
}
