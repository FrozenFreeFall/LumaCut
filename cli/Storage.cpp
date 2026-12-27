#include "Storage.h"
#include "LiveBridge.h"
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSet>

namespace cli {
namespace {
QString hash(const QByteArray &bytes) {
    return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex();
}
QByteArray serialize(const Context &ctx,const QString &path) {
    QString error;
    const auto bytes=ctx.p.serialize(path,error);
    if (bytes.isEmpty()) fail("INVALID_PROJECT",error);
    return bytes;
}
}
void writeBytes(const QString &path,const QByteArray &bytes) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes)!=bytes.size() || !f.commit())
        fail("WRITE_FAILED",path+" "+f.errorString());
}

QString Outputs::key(const QString &path) {
    const auto name=absolute(path);
#ifdef Q_OS_WIN
    return name.toCaseFolded();
#else
    return name;
#endif
}
bool Outputs::planned(const QString &file) const {return entries.contains(key(file));}
QString Outputs::input(const QString &file) const {
    const auto it=entries.constFind(key(file));
    return it==entries.cend()?absolute(file):it->staged;
}
QString Outputs::reserve(const QString &file,QString revision) {
    workspacePath(file);
    const auto path=absolute(file);
    const QFileInfo info(path);
    if (planned(path)) fail("DUPLICATE_OUTPUT","同一请求中输出路径重复 "+path);
    const auto folder=info.absolutePath();
    if (info.isSymLink() || info.fileName().isEmpty() || !QFileInfo(folder).isDir() || !QFileInfo(folder).isWritable())
        fail("INVALID_OUTPUT","请使用现有可写目录中的普通文件路径 "+path);
#ifdef Q_OS_WIN
    static const QRegularExpression forbidden(R"([<>:"/\\|?*\x00-\x1f]|[. ]$|^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$))",
                                              QRegularExpression::CaseInsensitiveOption);
    if (forbidden.match(info.fileName()).hasMatch()) fail("INVALID_OUTPUT","文件名无效 "+path);
#endif
    if (revision.isEmpty() && info.exists()) fail("OUTPUT_EXISTS","目标已存在，请使用新路径 "+path);
    if (info.suffix().compare("lcproj",Qt::CaseInsensitive)==0) {
        auto lock=std::make_unique<QLockFile>(path+".lock");
        lock->setStaleLockTime(0);
        if (dry ? QFileInfo::exists(path+".lock") : !lock->tryLock(0))
            fail("PROJECT_LOCKED","工程正被其他窗口使用或目录不可写，请另存 "+path);
        leases.push_back(std::move(lock));
    }
    if (!revision.isEmpty() && (!info.isFile() || digest(path)!=revision))
        fail("PROJECT_CHANGED","磁盘工程发生变化，请重新打开或另存 "+path);
    QString staged=path;
    if (!dry) {
        auto &temp=dirs[key(folder)];
        if (!temp) temp=std::make_shared<QTemporaryDir>(QDir(folder).filePath(".lumacut-cli-XXXXXX"));
        if (!temp->isValid()) fail("WRITE_FAILED",temp->errorString());
        staged=temp->filePath(info.fileName());
    }
    entries.insert(key(path),{path,staged,revision,{},false});
    return staged;
}

void Outputs::publish(const std::function<void()> &commitSession) {
    if (dry) return;
    for (auto &e:entries) {
        if (!QFileInfo::exists(e.staged)) fail("MISSING_OUTPUT","缺少预期输出 "+e.path);
        if (!e.revision.isEmpty()) {
            e.original=readFile(e.path);
            if (hash(e.original)!=e.revision) fail("PROJECT_CHANGED","工程已在外部修改 "+e.path);
        }
    }
    try {
        for (auto &e:entries) {
            if (!e.revision.isEmpty()) {
                if (QFileInfo(e.path).isSymLink() || digest(e.path)!=e.revision)
                    fail("PROJECT_CHANGED","工程已在外部修改 "+e.path);
                writeBytes(e.path,readFile(e.staged));
            } else {
                if (QFileInfo::exists(e.path) || !(QFileInfo(e.staged).isDir()
                        ? QDir().rename(e.staged,e.path) : QFile::rename(e.staged,e.path)))
                    fail("PUBLISH_FAILED","目标已被占用或不可写 "+e.path);
            }
            e.published=true;
        }
        commitSession();
    } catch (...) {
        QStringList failed;
        for (const auto &e:std::as_const(entries)) if (e.published) {
            if (!e.revision.isEmpty()) {
                try {writeBytes(e.path,e.original);} catch (const Error &) {failed<<e.path;}
            } else if (!QDir().rename(e.path,e.staged)) failed<<e.path;
        }
        if (!failed.isEmpty()) fail("ROLLBACK_FAILED","以下输出未能回滚，请核对 "+failed.join(", "));
        throw;
    }
}

Session::Session(const QDir &root,Context &ctx,Outputs &outputs)
    :root(root),ctx(ctx),outputs(outputs) {
    ctx.control=[this](const QJsonObject &a){return control(a);};
    const auto manifest=root.filePath("state.json");
    if (!QFileInfo::exists(manifest)) return;
    const auto state=parseObject(readFile(manifest));
    head=state["current"].toObject();
    points=state["checkpoints"].toObject();
    undo=state["undo"].toArray();redo=state["redo"].toArray();
    restore(head);
}

QJsonObject Session::snapshot() {
    const auto bytes=serialize(ctx,root.filePath("current.lcproj"));
    const auto id=hash(bytes);
    pending[id]=bytes;
    QJsonObject value{{"id",id},{"file",ctx.file},{"revision",ctx.revision},{"name",ctx.name}};
    if (ctx.pendingRecognition) value["pendingRecognition"]=true;
    return value;
}
void Session::restore(QJsonObject entry) {
    const auto id=entry["id"].toString();
    if (!QRegularExpression("^[a-f0-9]{64}$").match(id).hasMatch()) fail("INVALID_SESSION","会话记录无效");
    const auto file=root.filePath(id+".lcproj");
    const auto bytes=pending.contains(id)?pending.value(id):readFile(file);
    QString error;
    if (hash(bytes)!=id || !ctx.p.deserialize(file,bytes,error))
        fail("INVALID_SESSION","工程快照无效 "+error);
    ctx.name=entry["name"].toString();
    ctx.pendingRecognition=entry.value("pendingRecognition").toBool();
    ctx.file=entry["file"].toString();
    ctx.revision=entry["revision"].toString();
    ctx.mediaIds.clear();
    for (const auto &m:std::as_const(ctx.p.library)) ctx.mediaIds<<m.id;
}

void Session::before(const QString &name,bool mutates) {
    if (!mutates) return;
    changed=true;
    if (name=="project.open" || name=="project.restore" || name=="project.create") {
        undo={};redo={};points={};editing=false;ctx.pendingRecognition=false;
        return;
    }
    if (name=="undo" || name=="redo" || name=="history" || name=="checkpoint" ||
        name=="project.save" || name=="project.saveAs" || editing) return;
    undo.append(snapshot());
    while (undo.size()>50) undo.removeFirst();
    redo={};editing=true;
}

QJsonObject Session::control(const QJsonObject &a) {
    const auto action=a["action"].toString(), name=a["name"].toString();
    if (action.startsWith("project.")) {
        const auto path=a["file"].toString(ctx.file);
        if (!path.endsWith(".lcproj",Qt::CaseInsensitive)) fail("INVALID_PATH","请提供 .lcproj 文件名");
        const auto file=absolute(path);
        const bool same=!ctx.file.isEmpty() && QFileInfo(ctx.file)==QFileInfo(file);
        if (same && action!="project.save") fail("OUTPUT_EXISTS","备份或另存时请选择新路径");
        const auto staged=outputs.reserve(file,same?ctx.revision:QString{});
        // Paths in the JSON are relative to the final destination, never to staging.
        const auto data=serialize(ctx,file);
        if (!ctx.dry) writeBytes(staged,data);
        if (action!="project.backup") {
            ctx.file=file;ctx.revision=hash(data);
        }
        return {{"file",file},{"revision",hash(data)},{"bytes",data.size()}};
    }
    if (action=="edit.diff") {
        const auto baseline=a["checkpoint"].toString();
        if(!points.contains(baseline)) fail("UNKNOWN_CHECKPOINT","找不到还原点 "+baseline);
        auto original=ctx;
        try {
            restore(points.value(baseline).toObject());
            checkWorkspace(ctx.p);
            auto diff=projectDiff(ctx.p,original.p);
            ctx=std::move(original);
            return diff;
        } catch(...) {
            ctx=std::move(original);
            throw;
        }
    }
    if (action=="checkpoint") {
        if (points.contains(name)) fail("CHECKPOINT_EXISTS","还原点已存在 "+name);
        if (name.size()>128) fail("INVALID_ARGUMENT","还原点名称不能超过 128 字符");
        points[name]=snapshot();
    } else if (action=="rollback") {
        if (!points.contains(name)) fail("UNKNOWN_CHECKPOINT","找不到还原点 "+name);
        const auto file=ctx.file, revision=ctx.revision;
        restore(points[name].toObject());
        ctx.file=file;ctx.revision=revision;
    } else if (action=="undo" || action=="redo") {
        auto &from=action=="undo"?undo:redo;
        auto &to=action=="undo"?redo:undo;
        if (from.isEmpty()) fail("NO_HISTORY","当前没有可用历史记录");
        to.append(snapshot());
        const auto file=ctx.file,revision=ctx.revision;
        restore(from.takeAt(from.size()-1).toObject());
        ctx.file=file;ctx.revision=revision;
        editing=false;
    }
    return {{"undo",undo.size()},{"redo",redo.size()},{"checkpoints",QJsonArray::fromStringList(points.keys())},
            {"durationMs",ctx.p.duration()},{"file",ctx.file}};
}
void Session::prune() {
    QSet<QString> keep{head["id"].toString()};
    for (auto v:std::as_const(undo)) keep.insert(v.toObject()["id"].toString());
    for (auto v:std::as_const(redo)) keep.insert(v.toObject()["id"].toString());
    for (auto v:std::as_const(points)) keep.insert(v.toObject()["id"].toString());
    static const QRegularExpression file("^[a-f0-9]{64}\\.lcproj$");
    for (const auto &name:root.entryList({"*.lcproj"},QDir::Files|QDir::NoSymLinks))
        if (file.match(name).hasMatch() && !keep.contains(name.left(64))) root.remove(name);
}
void Session::commit() {
    if (ctx.dry || !changed) return;
    head=snapshot();
    for (auto it=pending.cbegin();it!=pending.cend();++it) {
        const auto path=root.filePath(it.key()+".lcproj");
        if (!QFileInfo::exists(path)) writeBytes(path,it.value());
    }
    QJsonObject state{{"current",head},{"checkpoints",points},{"undo",undo},{"redo",redo}};
    const auto bytes=QJsonDocument(state).toJson(QJsonDocument::Compact);
    if (bytes.size()>64*1024*1024) fail("TOO_LARGE","会话清单超过 64 MB");
    writeBytes(root.filePath("state.json"),bytes);
    prune();
}
}
