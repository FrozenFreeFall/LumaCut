#include "AVTools.h"
#include "RenderGraph.h"

#include <QApplication>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QDebug>
#include <cmath>

#define CHECK(expr) do { if (!(expr)) { qCritical()<<"Failed"<<#expr<<"at"<<__LINE__; return 1; } } while(0)

int main(int argc,char **argv) {
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    const QString ffmpeg=QStandardPaths::findExecutable("ffmpeg");
    if(ffmpeg.isEmpty()) return 77;
    QTemporaryDir dir;
    CHECK(dir.isValid());
    auto run=[&](QStringList args){
        QProcess process;
        process.setWorkingDirectory(dir.path());
        process.start(ffmpeg,QStringList{"-nostdin","-loglevel","error","-filter_complex_threads","2","-y"}+args);
        if(!process.waitForFinished(30000)||process.exitCode()!=0) {
            qWarning()<<process.readAllStandardError()<<args;
            return false;
        }
        return true;
    };
    CHECK(run({"-f","lavfi","-i","testsrc2=s=160x120:r=25:d=2","-f","lavfi","-i","anullsrc=d=2",
               "-f","lavfi","-i","sine=frequency=440:duration=2","-map","0:v","-map","1:a","-map","2:a",
               "-c:v","mpeg4","-c:a","pcm_s16le","input.mkv"}));
    Project project;project.fps=25;project.width=160;project.height=120;
    Clip video;video.media={dir.filePath("input.mkv"),2000,160,120,true,MediaKind::Video,2};video.outMs=800;
    project.library={video.media};
    ExportOptions o;o.fps=25;o.width=160;o.height=120;
    auto render=[&](bool audio,bool png=false) {
        o.encoder=png?"png":"libx264";o.endMs=png?o.startMs+40:project.duration();
        QString error;QStringList args;
        if(!buildRenderGraph(project,o,0,qRound64((o.endMs-o.startMs)*.025),dir.path(),true,audio,false,args,error)) {
            qWarning()<<error;return false;
        }
        if(png) args<<"-frames:v"<<"1"<<"frame.png";
        else args<<"-f"<<"null"<<"-";
        return run(args);
    };
    auto graph=[&]{
        QFile f(dir.filePath("render.ffgraph"));if(!f.open(QIODevice::ReadOnly)) return QByteArray{};
        return f.readAll();
    };
    auto c=video;
    c.fx={{"audioStream",1},{"pan",.25},{"compressor",true},{"limiter",true},{"pitch",-2},{"bass",2},{"middle",1},
          {"treble",-1},{"voiceFx","room"},{"optical",true},{"stabilize",true}};
    c.keys={{0,0,0,1,0,1,1},{400,.1,.1,1.1,5,.75,.8,"cubic:0.3:0.7"},{799,0,0,1,0,1,1,"bounce"}};
    auto next=video;next.transition="cross";next.transitionMs=300;
    project.clips={c,next};
    CHECK(render(true));
    CHECK(graph().contains("0:a:1]") && graph().contains("minterpolate") && graph().contains("deshake"));

    // At 600 ms the outgoing handle has turned blue, but the normal shot
    // ended on red. A held-frame dissolve or a reset on seek shows red here.
    CHECK(run({"-f","lavfi","-i","color=red:s=160x120:r=25:d=0.4[r];color=blue:s=160x120:r=25:d=0.4[b];"
        "color=lime:s=160x120:r=25:d=0.4[g];[r][b][g]concat=n=3:v=1:a=0","-c:v","ffv1","cut.mkv"}));
    Clip outgoing;outgoing.media={dir.filePath("cut.mkv"),1200,160,120,false,MediaKind::Video};
    outgoing.outMs=400;
    Clip incoming=outgoing;incoming.inMs=800;incoming.outMs=1200;
    incoming.transition="cross";incoming.transitionMs=400;
    project.clips={outgoing,incoming};
    o.startMs=600;
    CHECK(render(false,true));
    const auto dissolve=QImage(dir.filePath("frame.png")).pixelColor(80,60);
    CHECK(dissolve.red()<30 && dissolve.blue()>95 && dissolve.green()>95);
    o.startMs=0;
    project.tracks[0].fx={{"gain",.8},{"pan",.2}};
    project.tracks[6].fx={{"solo",true}};
    project.clips={video};
    CHECK(render(true));
    CHECK(!graph().contains("0:a:0]"));
    project.tracks[6].fx.clear();
    c=video;
    c.fx={{"region",true},{"regionW",.42},{"regionH",.3},{"regionX",.4},{"regionY",.65},{"blend","screen"}};
    c.mosaic=12;c.track=1;
    c.fx["tracking"]=QVariantList{QVariant(QVariantList{0,.4,.65}),QVariant(QVariantList{650,.6,.7})};
    project.clips={video,c};
    CHECK(render(false));
    CHECK(graph().contains("color=black:s=768x432")&&graph().contains("maskedmerge"));
    CHECK(AVAnalysis::applyTrack(project,0,1,c.fx.value("tracking").toList()));
    CHECK(project.clips.at(1).keys.size()==2);
    CHECK(std::abs(project.clips.at(1).keys.last().x-.1)<1e-5);
    c.mask="circle";c.mosaic=0;c.fx.remove("blend");
    project.clips={video,c};
    CHECK(render(false));
    c=video;
    c.mask="polygon";
    c.fx["polygon"]=QVariantList{QVariant(QVariantList{0.,0.}),QVariant(QVariantList{.5,0.}),
                                 QVariant(QVariantList{.5,1.}),QVariant(QVariantList{0.,1.})};
    project.clips={c};o.alpha=true;
    CHECK(render(false,true));
    const QImage image(dir.filePath("frame.png"));
    CHECK(!image.isNull() && image.pixelColor(40,60).alpha()>200 && image.pixelColor(130,60).alpha()<10);
    o.alpha=false;
    Clip text;text.media={"",604800000,0,0,false,MediaKind::Text};text.caption="Test";text.track=3;
    text.animation="typewriter";text.outMs=800;text.fx["glyphMs"]=QVariantList{0,80,240,540};
    Clip adjust=text;adjust.track=4;adjust.fx={{"adjustment",true}};adjust.brightness=.15;
    project.clips={video,adjust,text};
    CHECK(render(false));
    CHECK(graph().contains("alphaextract")&&graph().contains("blend=all_expr"));
    QString error;
    const auto path=dir.filePath("fx.lcproj");
    CHECK(project.save(path,error));
    Project loaded;
    CHECK(loaded.load(path,error));
    CHECK(loaded.clips.at(2).fx.value("glyphMs").toList().size()==4);
    CHECK(loaded.tracks.at(0).fx.value("gain").toDouble()==.8);
    AVAnalysis::Envelope envelope,delayed;
    envelope.rms.fill(0.,160);
    for(int i=0;i<160;++i) if(i<50 || i>=120) envelope.rms[i]=.02+.15*std::abs(std::sin(i*i*.05));
    const auto pauses=envelope.pauses(-40,400,100);
    CHECK(pauses.size()==1 && pauses.first().first==600 && pauses.first().second==1100);
    CHECK(envelope.onsets().size()>=2);
    delayed.rms.fill(0.,20);delayed.rms+=envelope.rms;
    double confidence;
    CHECK(envelope.offset(delayed,confidence)==-200 && confidence>.99);
    return 0;
}
