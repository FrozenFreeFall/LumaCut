#pragma once
#include "Cli.h"
#include <QDir>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QTemporaryDir>
#include <memory>
#include <vector>

namespace cli {
void writeBytes(const QString &path,const QByteArray &bytes);

// Outputs live beside their destinations so final publication never crosses
// volumes. Only an explicitly opened project with a matching revision may
// replace an existing file. Save its previous bytes for transaction rollback.
class Outputs {
    struct Entry {
        QString path, staged, revision;
        QByteArray original;
        bool published=false;
    };
    bool dry;
    QMap<QString,std::shared_ptr<QTemporaryDir>> dirs;
    QMap<QString,Entry> entries;
    std::vector<std::unique_ptr<QLockFile>> leases;
    static QString key(const QString &path);
public:
    explicit Outputs(bool dryRun):dry(dryRun) {}
    QString reserve(const QString &file,QString revision={});
    QString input(const QString &file) const;
    bool planned(const QString &file) const;
    void publish(const std::function<void()> &commitSession);
};

// A small, atomically replaced manifest points to immutable .lcproj snapshots.
// Only the manifest is authoritative, and a failed request leaves it untouched.
class Session {
    QDir root;
    QJsonObject head, points;
    QJsonArray undo,redo;
    bool changed=false,editing=false;
    Context &ctx;
    Outputs &outputs;
    QMap<QString,QByteArray> pending;
    QJsonObject snapshot();
    void restore(QJsonObject entry);
    QJsonObject control(const QJsonObject &a);
    void prune();
public:
    Session(const QDir &root,Context &ctx,Outputs &outputs);
    void before(const QString &name,bool mutates);
    void commit();
};
}
