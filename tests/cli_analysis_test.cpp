#include "MediaReader.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QImage>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPainter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <stdexcept>

namespace {
void check(bool ok,const QString &msg) { if (!ok) throw std::runtime_error(msg.toStdString()); }
struct Session {
    QString root,cli;
    QJsonObject call(QStringList args,QString error={}) const {
        QProcess p;
        p.setWorkingDirectory(root);
        p.start(cli,args<<"--json"<<"--session"<<"analysis");
        check(p.waitForStarted(),p.errorString());
        if (!p.waitForFinished(30000)) {
            p.kill();p.waitForFinished();
            check(false,"Timeout "+args.join(' '));
        }
        const auto bytes=p.readAllStandardOutput();
        const auto reply=QJsonDocument::fromJson(bytes).object();
        check(p.exitStatus()==QProcess::NormalExit && p.exitCode()==(error.isEmpty()?0:2) &&
              reply["success"]==error.isEmpty() && reply["error"].toObject()["code"].toString()==error,
              args.join(' ')+"\n"+QString::fromUtf8(bytes.right(4096))+"\n"+QString::fromUtf8(p.readAllStandardError().right(2048)));
        return reply["data"].toObject();
    }
};

void run(const Session &s) {
    using Array=QJsonArray;
    auto c=[&](QStringList args,QString error={}){return s.call(args,error);};
    c({"media.import","--file","sample.mp4","--id","src"});
    const auto metadata=c({"media.analyze","--id","src"});
    const Array cuts{1000,2000};
    check(metadata["width"]==320 && metadata["height"]==180 && metadata["streams"].toArray().size()==1 &&
          metadata["cuts"]==cuts,"Unexpected stream metadata or cuts");
    const auto shots=c({"media.scenes","--file","sample.mp4","--start","500","--end","2500"});
    check(shots["cuts"]==cuts && shots["scenes"].toArray().first().toObject()["time"]==750,"Incorrect subrange timestamps");
    c({"media.scenes","--id","src","--end","3200"},"INVALID_RANGE");
    c({"media.keyframes","--id","src","--times","[3000]"},"INVALID_RANGE");
    const auto frames=c({"media.keyframes","--id","src","--output","frames","--maxSize","160"})["frames"].toArray();
    check(frames.size()==3 && frames[1].toObject()["time"]==1500,"Expected one frame per scene");
    const QImage img(frames[1].toObject()["file"].toString());
    check(img.size()==QSize(160,90) && img.pixelColor(20,20).blue()>230,"Frame extraction");
    const auto dest=s.root+"/sheet.png";
    const QStringList sheet{"media.contactSheet","--id","src","--output",dest,"--columns","2","--times","[500,1500]"};
    c(sheet+QStringList{"--dry-run"});
    check(!QFileInfo::exists(dest),"Dry run wrote a sheet");
    const auto data=c(sheet);
    const QImage image(dest);
    check(image.size()==QSize(520,176) && data["count"]==2 && image.pixelColor(20,20).red()>230 &&
          image.pixelColor(290,20).blue()>230,"Unexpected contact sheet");
    const auto blur=c({"media.blurDetect","--id","src","--threshold","3"});
    check(blur["measured"].toInt()>0 && blur["count"].toInt()>0,"Expected blurred footage");
    const auto chapters=c({"media.chapters","--id","src","--mode","scene","--minDurationMs","500"});
    check(chapters["count"]==3 && chapters["chapters"].toArray().at(1).toObject()["start"]==1000,"Chapter intervals");
    const auto peaks=c({"media.highlights","--id","src","--windowMs","1000","--count","2"});
    check(peaks["samples"]==3 && peaks["highlights"].toArray().size()==2 &&
          peaks["highlights"].toArray().first().toObject()["start"]==2000,"Unexpected highlight ranking");
    check(c({"media.ocr","--id","src","--count","2","--dry-run"})["deferred"]==true,"OCR preview");
    c({"media.privacy","--id","src","--language","bad tag","--dry-run"},"INVALID_LANGUAGE");
    c({"clip.add","--media","src","--id","v"});
    const auto before=c({"color.scopes","--time","500","--mode","waveform"})["stats"].toObject();
    check(qAbs(before["meanY"].toDouble()-54.)<8,"Rec.709 red luma");
    c({"color.grade","--id","v","--red","[[0,0],[0,0.3],[1,1]]"},"INVALID_GRADE");
    c({"color.grade","--id","v","--hsl","[{\"center\":0,\"hue\":120,\"width\":60}]"});
    const auto scope=s.root+"/scope.png";
    const auto after=c({"color.scopes","--time","500","--mode","vectorscope","--output",scope})["stats"].toObject();
    check(QImage(scope).size()==QSize(800,512) && after["meanY"].toDouble()>145,"HSL red > green or vectorscope");
    c({"color.grade","--id","v","--reset","--red","[[0,0],[1,0]]","--midtones","[0,0,0.1]","--motionBlur","3"});
    const auto dark=c({"color.scopes","--time","500","--mode","histogram"})["stats"].toObject();
    check(dark["meanY"].toDouble()<10,"Red curve");
    c({"color.grade","--id","v","--reset"});
    check(c({"edit.byScenes","--id","v","--mode","markers"})["cuts"].toArray()==cuts,"Scene markers");
    check(c({"edit.byScenes","--id","v","--idPrefix","p","--dry-run"})["ids"].toArray()==Array{"v","p2","p3"},"Split preview");
    check(c({"edit.byScenes","--id","v","--idPrefix","p"})["ids"].toArray()==Array{"v","p2","p3"},"Split by scenes");
    const auto reframed=c({"edit.reframe","--profile","portrait","--mode","fill"});
    check(reframed["width"]==1080 && reframed["height"]==1920,"Portrait framing");
    c({"edit.reframe","--profile","square","--id","p3","--mode","follow","--intervalMs","400"});
    c({"edit.reframe","--width","127","--height","128"},"INVALID_SIZE");
    c({"clip.add","--media","src","--id","back","--in","200","--out","2520"});
    c({"clip.speed","--id","back","--speed","2"});
    c({"clip.reverse","--id","back"});
    const auto back=c({"edit.byScenes","--id","back","--mode","markers"});
    check(back["cuts"].toArray()==Array{3260,3760},"Trimmed reverse timeline markers at 2x");
    c({"subtitle.add","--text","Luma Cut","--start","100","--end","700"});
    const auto captions=c({"media.search","--scope","captions","--query","lumacut"});
    check(captions["count"]==1 && captions["matches"].toArray().first().toObject()["start"]==100,"Caption search");
    // Opt in when the Windows worker has an OCR language pack installed.
    if (qEnvironmentVariableIntValue("LUMACUT_TEST_OCR")==1) {
        QImage fixture(720,120,QImage::Format_RGB32);fixture.fill(Qt::white);
        QPainter painter(&fixture);
        QFont font("Arial");font.setPixelSize(54);painter.setFont(font);
        painter.drawText(12,75,"Tel 138 0123 4567");painter.end();
        check(fixture.save(s.root+"/ocr.png"),"Save OCR fixture");
        auto found=c({"media.search","--file","ocr.png","--query","13801234567"});
        check(found["count"].toInt()>0,"Windows OCR text search");
        const auto privacy=c({"media.privacy","--file","ocr.png"});
        const auto match=privacy["matches"].toArray().first().toObject();
        check(match["reason"]=="number" && !match.contains("text") && match["width"].toDouble()>0,
              "Expected a normalized, text-free privacy suggestion");
    }
}
}

int main(int argc,char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QGuiApplication app(argc,argv);
    try {
        const auto ffmpeg=toolPath("ffmpeg");
        if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
        QTemporaryDir tmp;
        check(tmp.isValid(),tmp.errorString());
        QProcess p;
        p.start(ffmpeg,{"-v","error","-nostdin","-f","lavfi","-i",
            "color=c=red:s=320x180:r=25:d=1[a];color=c=blue:s=320x180:r=25:d=1[b];"
            "testsrc2=s=320x180:r=25:d=1,gblur=sigma=4[c];[a][b][c]concat=n=3:v=1:a=0",
            "-c:v","mpeg4","-q:v","2",tmp.filePath("sample.mp4")});
        check(p.waitForStarted() && p.waitForFinished(20000) && p.exitCode()==0,"Video fixture "+p.errorString());
        qputenv("LUMACUT_CLI_HOME",tmp.filePath("state").toLocal8Bit());
        qputenv("LUMACUT_CACHE_DIR",tmp.filePath("cache").toLocal8Bit());
        auto exe=QCoreApplication::applicationDirPath()+"/LumaCut-CLI";
#ifdef Q_OS_WIN
        exe+=".exe";
#endif
        run({tmp.path(),exe});
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        return 1;
    }
}
