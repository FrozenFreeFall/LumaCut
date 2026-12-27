#include "Storage.h"
#include "LiveBridge.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace cli {
namespace {
QByteArray compact(const QJsonObject &o) {return QJsonDocument(o).toJson(QJsonDocument::Compact);}
QString token(const QString &name) {
    return QCryptographicHash::hash(name.toUtf8(),QCryptographicHash::Sha256).toHex();
}
QDir sessionRoot(const QString &session) {
    const auto base=qEnvironmentVariable("LUMACUT_CLI_HOME",QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    auto cwd=QDir::current().canonicalPath();
#ifdef Q_OS_WIN
    // Process launchers sometimes pass 8.3 aliases for the very same folder.
    const auto path=QDir::toNativeSeparators(cwd).toStdWString();
    const auto length=GetLongPathNameW(path.c_str(),nullptr,0);
    if (length) {
        std::wstring full(length,L'\0');
        const auto written=GetLongPathNameW(path.c_str(),full.data(),length);
        if (written && written<length)
            cwd=QDir::fromNativeSeparators(QString::fromWCharArray(full.data(),written));
    }
    cwd=cwd.toCaseFolded();
#endif
    return QDir(QDir(absolute(base)).filePath("sessions/"+token(cwd+QChar::Null+session)));
}
struct Job {
    const QString id, path;
    const QString nonce=QUuid::createUuid().toString(QUuid::WithoutBraces);
    QJsonObject status;
    QElapsedTimer last;
    bool enabled=false;
    Job(const QDir &dir,QString id):id(id),path(dir.filePath("job-"+token(id))) {}
    QJsonObject query(bool cancel) const {
        if (!QFileInfo::exists(path+".json")) fail("UNKNOWN_JOB","当前会话找不到任务 "+id);
        auto data=parseObject(readFile(path+".json"));
        const auto run=data.take("run").toString();
        if (data["state"]=="running") {
            QLockFile live(QFileInfo(path).absoluteDir().filePath("session.lock"));
            live.setStaleLockTime(0);
            if (live.tryLock(0)) data["state"]="interrupted";
        }
        if (cancel) {
            if (data["state"]!="running") fail("NOT_RUNNING","任务已结束");
            writeBytes(path+".cancel",run.toUtf8());
            data["cancelRequested"]=true;
        }
        return data;
    }
    bool cancelled() const {
        if (!enabled) return false;
        QFile request(path+".cancel");
        return request.open(QIODevice::ReadOnly) && request.read(128)==nonce.toUtf8();
    }
    void start(int size) {
        enabled=true;
        status={{"job",id},{"run",nonce},{"state","running"},{"percent",0},{"total",size},
                {"pid",QCoreApplication::applicationPid()}};
        writeBytes(path+".json",compact(status));
        last.start();
    }
    void report(int index,int percent,const QString &action,const QString &message) {
        if (!enabled) return;
        const int total=status["total"].toInt();
        status["action"]=action;status["index"]=index;
        status["percent"]=qBound(0,(index*100+percent)/total,99);
        status["message"]=message;
        if (last.elapsed()<100 && percent!=0) return;
        // These callbacks can run inside Qt signals. Never unwind through Qt.
        try {writeBytes(path+".json",compact(status));} catch (const Error &) {}
        last.restart();
    }
    void finish(const QString &state,const QString &message) {
        if (!enabled) return;
        status["state"]=state;
        status["message"]=message;
        if (state=="completed") status["percent"]=100;
        try {writeBytes(path+".json",compact(status));} catch (const Error &) {}
        QFile::remove(path+".cancel");
    }
};

struct IsolatedCache {
    QByteArray old;
    std::unique_ptr<QTemporaryDir> tmp;
    explicit IsolatedCache(bool dry) {
        if (!dry) return;
        tmp=std::make_unique<QTemporaryDir>();
        if (!tmp->isValid()) fail("TEMP_FAILED",tmp->errorString());
        old=qgetenv("LUMACUT_CACHE_DIR");
        qputenv("LUMACUT_CACHE_DIR",tmp->path().toUtf8());
    }
    ~IsolatedCache() {
        if (!tmp) return;
        if (old.isNull()) qunsetenv("LUMACUT_CACHE_DIR");
        else qputenv("LUMACUT_CACHE_DIR",old);
    }
};
}

QJsonObject execute(const Registry &r,QJsonObject request,QString session,bool dry) {
    const auto action=request.value("action").toString();
    const auto jobName=request.take("job").toString("default");
    if (session.trimmed().isEmpty() || session.size()>128 || jobName.trimmed().isEmpty() || jobName.size()>128)
        fail("INVALID_ID","会话名和任务名须为 1–128 个字符");
    const auto dir=sessionRoot(session);
    Job job(dir,jobName);
    Context ctx;
    ctx.dry=dry;
    const bool batch=request.contains("actions");
    if (!batch) {
        r.validate(request);
        if (action=="cancel" || action=="progress") {
            if (dry && action=="cancel") fail("INVALID_ACTION","预演不能取消运行中的任务");
            return job.query(action=="cancel");
        }
        if (action.startsWith("desktop.") || action=="help" || action=="schema" || action=="capabilities" || action=="version" ||
            action=="queue.list" || action=="queue.pause" || action=="queue.resume")
            return r.get(action).handler(ctx,request);
    }
    QJsonArray actions;
    QJsonObject init;
    if (batch) {
        for (auto i=request.begin();i!=request.end();++i)
            if (i.key()!="project" && i.key()!="actions") fail("UNKNOWN_ARGUMENT","未知任务字段 "+i.key());
        actions=request["actions"].toArray();
        if (request.contains("project")) {
            const auto project=request["project"];
            if (project.isString()) init={{"action","project.open"},{"file",project}};
            else if (project.isObject()) {
                init=project.toObject();
                if (init.contains("action")) fail("INVALID_PROJECT","project 配置不能包含 action");
                init["action"]="project.create";
            } else fail("INVALID_PROJECT","project 应为工程路径或新工程参数");
            r.validate(init);
        }
    } else actions.append(request);
    if (actions.isEmpty() || actions.size()>10000) fail("INVALID_TASK","actions 需包含 1 至 10000 个操作");
    for (int i=0;i<actions.size();++i) {
        const auto a=actions[i].toObject();
        const auto key=a["action"].toString();
        try {
            r.validate(a);
            if (batch && standalone(key)) fail("INVALID_ACTION","请在批任务之外单独运行 "+key);
            if (!r.get(key).handler) fail("INVALID_ACTION","传输与任务控制命令不能作为剪辑操作 "+key);
        } catch (Error &error) {error.index=i;error.action=key;throw;}
    }

    IsolatedCache cache(dry);
    std::unique_ptr<QLockFile> lock;
    if (!dry) {
        if (!QDir().mkpath(dir.path())) fail("WRITE_FAILED","无法建立会话目录");
        lock=std::make_unique<QLockFile>(dir.filePath("session.lock"));
        lock->setStaleLockTime(0);
        if (!lock->tryLock(0)) fail("SESSION_BUSY","当前会话正在运行，请查询进度或选择独立会话");
    }
    Outputs outputs(dry);
    ctx.stage=[&](QString file){return outputs.reserve(file);};
    ctx.input=[&](QString file){return outputs.input(file);};
    ctx.planned=[&](QString file){return outputs.planned(file);};
    ctx.cancelled=[&](){return job.cancelled();};
    Session state(dir,ctx,outputs);
    checkWorkspace(ctx.p);
    if (!dry && (batch || (action!="inspect" && action!="history"))) job.start(int(actions.size()));
    QJsonArray results;
    Project baseline;
    QJsonObject changes;
    int index=-1;
    QString key;
    try {
        if (!init.isEmpty()) {
            key=init["action"].toString();
            state.before(key,true);
            r.get(key).handler(ctx,init);
        }
        if(batch && dry) baseline=ctx.p;
        for (index=0;index<actions.size();++index) {
            const auto a=actions[index].toObject();
            key=a["action"].toString();
            const auto &command=r.get(key);
            ctx.progress=[&](int pct,QString msg){job.report(index,pct,key,msg);};
            ctx.progress(0,key);
            if (job.cancelled()) fail("CANCELLED","任务已取消");
            state.before(key,command.mutates);
            auto result=command.handler(ctx,a);
            if (command.mutates) checkWorkspace(ctx.p);
            results.append(QJsonObject{{"action",key},{"data",result}});
        }
        if (job.cancelled()) fail("CANCELLED","任务已取消");
        if (dry) {
            QString error;
            if(batch) changes=projectDiff(baseline,ctx.p);
            if (ctx.p.serialize("validate.lcproj",error).isEmpty()) fail("INVALID_PROJECT",error);
        }
        outputs.publish([&]{state.commit();});
        job.finish("completed","完成");
    } catch (Error &e) {
        job.finish(e.code=="CANCELLED"?"cancelled":"failed",e.message);
        if (index<actions.size()) {e.index=index;e.action=key;}
        throw;
    }
    if (!batch) return results.first().toObject()["data"].toObject();
    QJsonObject response{{"results",results},{"count",results.size()},{"durationMs",ctx.p.duration()},{"dryRun",dry}};
    if(dry) response["changes"]=changes;
    return response;
}
}
