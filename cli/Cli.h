#pragma once

#include "Types.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <functional>

namespace cli {
struct Error {
    QString code, message;
    int index=-1;
    QString action;
};
[[noreturn]] void fail(QString code, QString message);
struct Context {
    Project p;
    QStringList mediaIds;
    QString name, file, revision;
    bool dry=false;
    bool pendingRecognition=false; // The T1 cue count is unknown during a dry run.
    std::function<QString(QString)> stage, input;
    std::function<bool(QString)> planned;
    std::function<void(int,QString)> progress;
    std::function<bool()> cancelled;
    std::function<QJsonObject(const QJsonObject &)> control;
};

int trackIndex(const Project &p, QString alias);
QString trackName(const Project &p,int index);
int clipIndex(const Project &p,QString id);
int mediaIndex(const Context &ctx,QString id);
QString newClipId(const Project &p,QString requested={});
void setWorkspaceLimit(const QString &root);
void workspacePath(const QString &path);
void checkWorkspace(const Project &project);
QString absolute(QString path);
QString digest(const QString &path);
QByteArray readFile(const QString &path, qint64 limit=64*1024*1024);
QJsonObject parseObject(QByteArray bytes);
QJsonObject inspect(const Context &, const QJsonObject &);
using Fields=QMap<QString,QString>;
using Handler=std::function<QJsonObject(Context &,const QJsonObject &)>;
struct Command {
    QString description;
    Fields fields;
    Handler handler;
    bool mutates;
};
struct Registry {
    QMap<QString,Command> commands;
    Registry();
    void add(QString name, QString description, Fields fields, Handler handler, bool mutates=true);
    const Command &get(QString name) const;
    QJsonObject schema(QString name={}) const;
    void validate(const QJsonObject &a) const;
    QJsonObject arguments(QStringList args) const;
};
void registerEditing(Registry &r);
void registerEffects(Registry &r);
void registerRendering(Registry &r);
void registerLibrary(Registry &r);
void registerProjects(Registry &r);
void registerVoiceTools(Registry &r);
void registerPaperEdit(Registry &r);
void registerSeries(Registry &r);
void registerAnalysis(Registry &r);
void registerLive(Registry &r);
void registerGrading(Registry &r);
void registerPro(Registry &r);
void registerExchange(Registry &r);
inline bool standalone(const QString &key) {
    return key=="batch.run" || key.startsWith("queue.") || key.startsWith("desktop.");
}
QJsonObject execute(const Registry &r,QJsonObject request,QString session,bool dry=false);
}
