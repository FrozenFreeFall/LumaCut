#include "MediaReader.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <stdexcept>

namespace {
void check(bool ok,const QString &message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}

struct Client {
    QString exe,dir;

    void start(QProcess &child,QStringList args) const {
        child.setWorkingDirectory(dir);
        child.setStandardInputFile(QProcess::nullDevice());
        child.start(exe,args<<"--session"<<"jobs");
        if (!child.waitForStarted(5000)) check(false,child.errorString());
    }

    QJsonObject finish(QProcess &child,int expected) const {
        if (child.state()!=QProcess::NotRunning && !child.waitForFinished(15000)) {
            child.kill();
            child.waitForFinished();
            check(false,"Timed out: "+child.arguments().join(' '));
        }
        const auto bytes=child.readAllStandardOutput();
        const auto result=QJsonDocument::fromJson(bytes).object();
        check(child.exitStatus()==QProcess::NormalExit &&
              (child.exitCode()==expected || (expected<0 && (child.exitCode()==0 || child.exitCode()==2))) &&
              result["success"].isBool() && result["success"].toBool()==(child.exitCode()==0),
              child.arguments().join(' ')+" returned "+QString::number(child.exitCode())+"\n"+
              QString::fromUtf8(bytes.right(4096))+"\n"+QString::fromUtf8(child.readAllStandardError().right(4096)));
        return result;
    }

    QJsonObject call(QStringList args,int expected=0) const {
        QProcess child;
        start(child,args);
        const auto response=finish(child,expected);
        return response[expected?"error":"data"].toObject();
    }

    void waitForExport(QProcess &worker) const {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed()<30000) {
            if (worker.waitForFinished(50) || worker.state()==QProcess::NotRunning) {
                check(false,"Export stopped before cancellation: "+QString::fromUtf8(worker.readAllStandardOutput())+
                      QString::fromUtf8(worker.readAllStandardError()));
            }
            QProcess poll;
            start(poll,{"progress","--job","movie"});
            const auto response=finish(poll,-1);
            if (!response["success"].toBool()) {
                // The first query may arrive before the worker registers its job.
                check(response["error"].toObject()["code"]=="UNKNOWN_JOB","Could not poll active job");
                continue;
            }
            const auto data=response["data"].toObject();
            check(data["job"]=="movie" && data["state"]=="running" && data["total"].toInt()==3 &&
                  data["pid"].toInteger()==worker.processId(),"Wrong running job");
            // Two of three actions are complete at 66%. Wait for actual encoder progress.
            const auto percent=data["percent"].toInt(-1);
            check(percent>=0 && percent<100,"Invalid progress value");
            if (data["action"]=="export" && data["index"].toInt()==2 && percent>66) return;
        }
        check(false,"No encoder progress within 30 seconds");
    }
};

void testJobs(const Client &client) {
    client.call({"project.create","--name","before","--width","960","--height","540","--fps","25"});
    client.call({"checkpoint","--name","saved"});
    const auto before=client.call({"inspect"});
    const auto history=client.call({"history"});
    QFile file(QDir(client.dir).filePath("job.json"));
    const QByteArray task=R"({"actions":[
        {"action":"subtitle.add","text":"cancelled render","duration":240000},
        {"action":"project.save","file":"staged.lcproj"},
        {"action":"export","output":"movie.mp4","preset":"fast","videoKbps":500}
    ]})";
    check(file.open(QIODevice::WriteOnly|QIODevice::NewOnly) && file.write(task)==task.size(),file.errorString());
    file.close();
    const auto entries=[&]{
        return QDir(client.dir).entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot,QDir::Name);
    };
    const auto original=entries();
    QProcess worker;
    client.start(worker,{"run","--file","job.json","--job","movie"});
    try {
        client.waitForExport(worker);
        const auto busy=client.call({"project.update","--name","blocked"},3);
        check(busy["code"]=="SESSION_BUSY","Concurrent edit acquired a busy session");
        const auto cancel=client.call({"cancel","--job","movie"});
        check(cancel["cancelRequested"].toBool() && cancel["job"]=="movie" &&
              cancel["pid"].toInteger()==worker.processId(),"Cancellation did not target the export");
    } catch (...) {
        // Give the CLI a chance to stop its FFmpeg child even on assertion failure.
        try { client.call({"cancel","--job","movie"}); } catch (...) {}
        worker.waitForFinished(5000);
        throw;
    }
    const auto error=client.finish(worker,130)["error"].toObject();
    check(error["code"]=="CANCELLED" && error["action"]=="export" && error["index"].toInt()==2,
          "Expected CANCELLED at the export step");
    const auto final=client.call({"progress","--job","movie"});
    check(final["state"]=="cancelled" && final["percent"].toInt()<100,"Cancelled job incorrectly completed");
    check(client.call({"cancel","--job","movie"},2)["code"]=="NOT_RUNNING","Inactive job accepted cancellation");
    check(entries()==original,"Cancellation left an output, project lock or temporary directory");
    QDirIterator leftovers(QDir(client.dir).filePath("state"),{"*.cancel","*.lock"},
                           QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);
    check(!leftovers.hasNext(),"Session still locked or has a pending cancellation");
    check(client.call({"inspect"})==before && client.call({"history"})==history,
          "Cancelled task changed the timeline, history or checkpoints");
    client.call({"project.update","--name","after","--job","movie"});
    const auto retry=client.call({"progress","--job","movie"});
    check(retry["state"]=="completed" && retry["percent"].toInt()==100 &&
          client.call({"inspect"})["name"]=="after","Could not reuse the session and job ID");
}
} // namespace

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        QTemporaryDir tmp;
        check(tmp.isValid(),tmp.errorString());
        qputenv("LUMACUT_CLI_HOME",tmp.filePath("state").toLocal8Bit());
        qputenv("LUMACUT_CACHE_DIR",tmp.filePath("cache").toLocal8Bit());
        const auto ffmpeg=toolPath("ffmpeg");
        if (ffmpeg.isEmpty()) return 77;
        QProcess encoders;
        encoders.start(ffmpeg,{"-nostdin","-hide_banner","-encoders"});
        check(encoders.waitForFinished(10000),"Cannot query FFmpeg encoders");
        if (!encoders.readAllStandardOutput().contains(" libx264 ")) return 77;
        auto exe=QCoreApplication::applicationDirPath()+"/LumaCut-CLI";
#ifdef Q_OS_WIN
        exe+=".exe";
#endif
        testJobs({exe,tmp.path()});
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        return 1;
    }
}
