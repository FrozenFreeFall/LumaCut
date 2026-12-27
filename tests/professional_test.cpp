#include "LiveBridge.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QTemporaryDir>
#define CHECK(x) do {if(!(x)) {qCritical()<<__LINE__<<#x;return 1;}} while(0)
using Obj=QJsonObject;
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    cli::Registry r;
    cli::Context c;
    auto &p=c.p;
    auto run=[&](QString name,Obj a=Obj{}) {
        a["action"]=name;
        r.validate(a);
        return r.get(name).handler(c,a);
    };
    try {
        Media video{dir.filePath("camera.mp4"),10000,1280,720,true,MediaKind::Video,1};
        p.library.append(video);
        for(int i=0;i<3;++i) {
            Clip clip;
            clip.media=video;
            clip.id=QString("v%1").arg(i);
            clip.inMs=1000;clip.outMs=3000;
            p.clips.append(clip);
        }
        cli::identifyMedia(c);
        auto before=p;
        run("clip.slip",{{"id","v1"},{"deltaMs",600}});
        CHECK(p.duration()==6000 && p.clips[1].inMs==1600 && p.startOf(1)==2000);
        run("clip.roll",{{"id","v0"},{"deltaMs",300}});
        CHECK(p.duration()==6000 && p.startOf(1)==2300 && p.clips[1].inMs==1900);
        run("clip.slide",{{"id","v1"},{"deltaMs",-200}});
        CHECK(p.duration()==6000 && p.startOf(1)==2100 && p.clips[1].duration()==1700 && p.startOf(2)==3800);
        CHECK(cli::projectDiff(before,p)["modified"].toArray().size()==3);
        run("clip.jl",{{"id","v1"},{"mode","J"},{"duration",200}});
        CHECK(p.clips.last().startMs==1900 && p.clips.last().duration()==1900);
        p=before;
        run("sequence.create",{{"name","副本"},{"duplicate",true}});
        CHECK(p.activeSequence=="副本" && p.sequences.size()==1);
        run("clip.slip",{{"id","v1"},{"deltaMs",200}});
        run("sequence.switch",{{"name","主序列"}});
        CHECK(p.clips[1].inMs==1000 && p.sequences.value("副本")->clips[1].inMs==1200);
        QString error;
        auto file=dir.filePath("工作.lcproj");
        CHECK(p.save(file,error));
        Project reopened;
        CHECK(reopened.load(file,error));
        CHECK(reopened.sequences.value("副本")->library.first().path==video.path);
        p=reopened;
        run("sequence.insert",{{"name","副本"}});
        CHECK(p.duration()==12000 && !p.clips.last().compoundId.isEmpty());
        p=before;
        auto other=p.clips.first();
        other.track=1;other.id="angle";other.outMs=7000;
        p.clips.append(other);
        auto cuts=QJsonArray{Obj{{"time",0},{"track","V1"}},Obj{{"time",1200},{"track","V2"}},Obj{{"time",4500},{"track","V1"}}};
        run("multicam.cut",{{"cuts",cuts}});
        CHECK(p.tracks.size()==10 && p.clips.size()==7 && p.clips[5].startMs==1200 && p.clips[5].duration()==3300);
        CHECK(p.tracks[0].hidden && !p.tracks[0].muted && p.tracks[1].muted && p.tracks.last().muted);
        run("multicam.cut",{{"cuts",cuts}});
        CHECK(p.tracks.size()==10 && p.clips.size()==7 && p.duration()==6000);
        CHECK(p.save(file,error));
        p.tracks[1].locked=true;
        bool blocked=false;
        try {run("multicam.cut",{{"cuts",cuts}});} catch(const cli::Error &e) {blocked=e.code=="TRACK_LOCKED";}
        CHECK(blocked);
    } catch(const cli::Error &e) {qCritical()<<e.code<<e.message;return 1;}
    return 0;
}
