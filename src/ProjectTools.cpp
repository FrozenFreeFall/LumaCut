#include "ProjectTools.h"
#include <QStorageInfo>
#include <QSet>
#include "MediaReader.h"

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDirIterator>
#include <QEventLoop>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QMutex>
#include <QProgressDialog>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>

#include <atomic>
#include <utility>

namespace {
QString dataFolder(const QString &name)
{
    // The offscreen suite runs with a dedicated, automatically cleaned temporary directory.
    const QString base = QStandardPaths::isTestModeEnabled()
        ? QDir::temp().filePath(QCoreApplication::applicationName())
        : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    for (const QString &root : {base,QDir::temp().filePath("LumaCut")}) {
        if (root.isEmpty()) continue;
        const QString path = QDir(root).filePath(name);
        if (QDir().mkpath(path) && QFileInfo(path).isWritable()) return path;
    }
    return {};
}

QString uniqueName()
{
    return QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + "-" +
        QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString logPath;
QMutex logMutex;
QtMessageHandler previous = nullptr;

void logMessage(QtMsgType type, const QMessageLogContext &ctx, const QString &message)
{
    {
        const QMutexLocker guard(&logMutex);
        QFile f(logPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append) && f.size() < 8*1024*1024) {
            const auto line = QDateTime::currentDateTime().toString(Qt::ISODateWithMs) +
                " " + qFormatLogMessage(type,ctx,message).left(8192) + "\n";
            f.write(line.toUtf8());
        }
    }
    if (previous) previous(type,ctx,message);
}

void backup(const QString &path)
{
    const QString folder = dataFolder("Backups");
    if (folder.isEmpty() || QFileInfo(path).absolutePath() == folder) return;
    const QFileInfo info(path);
    const QString prefix = QString::number(qulonglong(qHash(info.absoluteFilePath().toCaseFolded(),0)),16) + "-";
    const QString stamp = info.lastModified().toString("yyyyMMdd-HHmmss-zzz");
    const QString title = info.completeBaseName().left(50);
    QDir dir(folder);
    QLockFile lock(dir.filePath(prefix+"versions.lock"));
    if (!lock.tryLock()) return;
    const QString file = dir.filePath(prefix+stamp+"-"+title+".lcproj");
    if (QFileInfo::exists(file)) return;
    // Re-serialize so relative paths continue to resolve from the backup folder.
    Project project;
    QString error;
    if (!project.load(path,error) || !project.save(file,error)) {
        qWarning() << "Project backup failed" << error;
        return;
    }
    const auto versions = dir.entryList({prefix+"*.lcproj"},QDir::Files | QDir::NoSymLinks,QDir::Time);
    for (int i = 10; i < versions.size(); ++i) dir.remove(versions.at(i));
}

void updateRecent(const QString &path)
{
    const auto folder = dataFolder("Recent");
    if (folder.isEmpty()) return;
    QLockFile lock(QDir(folder).filePath("recent.lock"));
    if (!lock.tryLock(250)) return;
    QSettings settings(QDir(folder).filePath("list.ini"),QSettings::IniFormat);
    settings.sync();
    auto list = settings.value("projects/recent").toStringList();
    for (int i = int(list.size())-1; i >= 0; --i)
        if (path.isEmpty() || list.at(i).compare(path,Qt::CaseInsensitive) == 0) list.removeAt(i);
    if (!path.isEmpty()) list.prepend(path);
    settings.setValue("projects/recent",list.mid(0,12));
    settings.sync();
}

using Stop = std::atomic_bool;
template<class Work>
bool runTask(QWidget *window, const QString &title, Work work)
{
    QProgressDialog dialog(title,QObject::tr("取消"),0,0,window);
    dialog.setWindowTitle("LumaCut");
    dialog.setMinimumWidth(340);
    dialog.setWindowModality(Qt::WindowModal);
    dialog.setMinimumDuration(0);
    dialog.setAutoClose(false);
    Stop stop(false);
    QEventLoop wait;
    QFutureWatcher<void> watcher;
    QObject::connect(&dialog,&QProgressDialog::canceled,&wait,[&]{ stop.store(true); });
    QObject::connect(&watcher,&QFutureWatcher<void>::finished,&wait,&QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run([&]{ work(stop); }));
    dialog.show();
    if (!watcher.isFinished()) wait.exec();
    watcher.waitForFinished();
    return !stop.load();
}

// Inactive sequences are immutable snapshots shared with undo history. Visit
// them once and replace only those changed by the requested operation.
template<class Visit>
void visitSequences(const Project &project,Visit visit)
{
    visit(project);
    for (const auto &sequence:project.sequences)
        if (sequence) visit(*sequence);
}
template<class Edit>
void editSequences(Project &project,Edit edit)
{
    edit(project);
    for (auto &sequence:project.sequences) {
        if (!sequence) continue;
        Project copy=*sequence;
        if (edit(copy)) sequence=std::make_shared<const Project>(std::move(copy));
    }
}
QString resourceKey(const QString &path)
{
    if (path.isEmpty()) return {};
    auto key=QDir::cleanPath(path);
#ifdef Q_OS_WIN
    key=key.toCaseFolded();
#endif
    return key;
}
QStringList resources(const Project &project)
{
    QStringList result;
    QSet<QString> files;
    auto append=[&](const QString &path) {
        const auto key=resourceKey(path);
        if (!key.isEmpty() && !files.contains(key)) {
            files.insert(key);
            result.append(path);
        }
    };
    visitSequences(project,[&](const Project &sequence) {
        for (const auto &m:sequence.library) append(m.path);
        for (const auto &c:sequence.clips) append(c.lut);
    });
    return result;
}

void mapResources(Project &project, const QHash<QString,QString> &paths,
                  const QHash<QString,Media> &resolved={})
{
    QHash<QString,QString> mapping;
    for (auto it=paths.cbegin();it!=paths.cend();++it)
        mapping.insert(resourceKey(it.key()),it.value());
    editSequences(project,[&](Project &sequence) {
        bool changed=false;
        auto remap=[&](QString &path) {
            const auto it=mapping.constFind(resourceKey(path));
            if (it==mapping.cend()) return;
            path=it.value();
            changed=true;
        };
        auto remapMedia=[&](Media &m) {
            const auto found=resolved.constFind(resourceKey(m.path));
            if (m.estimated && found!=resolved.cend()) {
                auto actual=found.value();
                actual.id=m.id;actual.tags=m.tags;actual.folder=m.folder;actual.favorite=m.favorite;
                m=std::move(actual);
                changed=true;
            } else remap(m.path);
        };
        for (auto &media:sequence.library) remapMedia(media);
        for (auto &clip:sequence.clips) {
            if (!clip.isText()) remapMedia(clip.media);
            remap(clip.lut);
        }
        return changed;
    });
}
}

void installLogHandler()
{
    if (!logPath.isEmpty()) return;
    const auto folder = dataFolder("Logs");
    if (folder.isEmpty()) return;
    const QDir dir(folder);
    for (const auto &file : dir.entryInfoList({"LumaCut-*.log"}, QDir::Files | QDir::NoSymLinks))
        if (file.lastModified().daysTo(QDateTime::currentDateTime()) > 30) QFile::remove(file.filePath());
    logPath = dir.filePath("LumaCut-" + uniqueName() + ".log");
    previous = qInstallMessageHandler(logMessage);
    qAddPostRoutine([]{
        qInstallMessageHandler(previous);
        logPath.clear();
    });
    qInfo() << "LumaCut started, Qt" << qVersion();
}

ProjectTools::ProjectTools(QWidget *parent)
    : QObject(parent), window_(parent), timer_(new QTimer(this))
{
    timer_->setSingleShot(true);
    timer_->setInterval(qBound(2,QSettings().value("draftSeconds",5).toInt(),300)*1000);
    connect(timer_,&QTimer::timeout,this,[this]{ flushDraft(); });
    const auto folder = dataFolder("Recovery");
    if (folder.isEmpty()) return;
    draft_ = QDir(folder).filePath(uniqueName()+".lcproj");
    lock_ = std::make_unique<QLockFile>(draft_+".lock");
    lock_->setStaleLockTime(0);
    if (!lock_->tryLock()) draft_.clear();
}

ProjectTools::~ProjectTools() = default;

void ProjectTools::dirty(const Project &p)
{
    pending_ = p;
    if (!timer_->isActive()) timer_->start(qBound(2,QSettings().value("draftSeconds",5).toInt(),300)*1000);
}

bool ProjectTools::flushDraft()
{
    timer_->stop();
    QString error;
    if (!draft_.isEmpty() && pending_.save(draft_,error)) {
        reported_ = false;
        return true;
    }
    qWarning() << "Could not save project draft" << error;
    if (!reported_) {
        reported_ = true;
        QMessageBox::warning(window_,tr("草稿保存失败"),tr("请手动保存工程。\n")+error);
    }
    return false;
}

void ProjectTools::reset()
{
    timer_->stop();
    pending_ = {};
    if (!draft_.isEmpty() && QFileInfo::exists(draft_) && !QFile::remove(draft_))
        qWarning() << "Could not remove saved draft";
}

void ProjectTools::offerRecovery()
{
    const auto folder = dataFolder("Recovery");
    if (folder.isEmpty()) return;
    const auto drafts = QDir(folder).entryInfoList({"*.lcproj"},QDir::Files | QDir::NoSymLinks,QDir::Time);
    for (const auto &draft : drafts) {
        const auto path = draft.absoluteFilePath();
        if (path == draft_) continue;
        QLockFile lock(path+".lock");
        lock.setStaleLockTime(0); // Do not recover work open in another running process.
        if (!lock.tryLock() || !QFileInfo::exists(path)) continue;
        QString error;
        Project p;
        if (!p.load(path,error)) {
            qWarning() << "Unreadable recovery project" << error;
            continue;
        }
        const auto info = tr("发现 %1 保存的未完成草稿，共 %2 个片段。\n恢复后可另存为新工程。")
            .arg(draft.lastModified().toString("yyyy-MM-dd HH:mm:ss")).arg(p.clips.size());
        QMessageBox box(QMessageBox::Question,tr("恢复未完成的工程"),info,QMessageBox::NoButton,window_);
        auto *restore = box.addButton(tr("恢复"),QMessageBox::AcceptRole);
        auto *discard = box.addButton(tr("删除此草稿"),QMessageBox::DestructiveRole);
        box.addButton(tr("稍后"),QMessageBox::RejectRole);
        box.setDefaultButton(restore);
        box.exec();
        if (box.clickedButton() == discard) {
            QFile::remove(path);
            continue;
        }
        if (box.clickedButton() != restore) return;
        emit recovered(p);
        dirty(p);
        if (flushDraft()) QFile::remove(path);
        return;
    }
}

void ProjectTools::remember(QString path)
{
    if (path.isEmpty() || !QFileInfo(path).isFile()) return;
    path = QFileInfo(path).absoluteFilePath();
    updateRecent(path);
    backup(path);
}

void ProjectTools::addMenu(QMenu *menu)
{
    auto *recent = menu->addMenu(tr("最近工程"));
    connect(recent,&QMenu::aboutToShow,this,[this,recent]{
        recent->clear();
        const auto folder = dataFolder("Recent");
        if (folder.isEmpty()) {
            recent->addAction(tr("无法访问工程历史记录"))->setEnabled(false);
            return;
        }
        QSettings settings(QDir(folder).filePath("list.ini"),QSettings::IniFormat);
        settings.sync();
        const auto list = settings.value("projects/recent").toStringList();
        if (list.isEmpty()) recent->addAction(tr("暂无最近工程"))->setEnabled(false);
        for (const auto &path : list) {
            auto *act = recent->addAction(QDir::toNativeSeparators(path).replace("&","&&"),
                                        this,[this,path]{ emit openRequested(path); });
            act->setEnabled(QFileInfo(path).isFile());
        }
        recent->addSeparator();
        recent->addAction(tr("清空列表"),this,[]{ updateRecent({}); })->setEnabled(!list.isEmpty());
        recent->addAction(tr("查看历史备份"),this,[]{
            const auto folder = dataFolder("Backups");
            if (!folder.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
        });
        recent->addAction(tr("查看运行日志"),this,[]{
            const auto folder = dataFolder("Logs");
            if (!folder.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
        });
    });
}

void ProjectTools::relink(const Project &p)
{
    QStringList missing;
    QSet<QString> wanted;
    QHash<QString,QList<Media>> originals;
    QHash<QString,qint64> requiredUntil;
    QSet<QString> needsAudio;
    QSet<QString> used;
    visitSequences(p,[&](const Project &sequence) {
        for (const auto &m:sequence.library) {
            if (!m.estimated && QFileInfo(m.path).isFile()) used.insert(m.path.toCaseFolded());
            else originals[resourceKey(m.path)].append(m);
        }
        for (const auto &clip:sequence.clips) {
            if (clip.isText() || !clip.media.estimated) continue;
            const auto key=resourceKey(clip.media.path);
            const auto end=clip.freeze?clip.inMs+1:clip.outMs;
            requiredUntil[key]=qMax(requiredUntil.value(key),end);
            if (clip.isAudio()) needsAudio.insert(key);
        }
    });
    for (const auto &file : resources(p)) {
        if (originals.contains(resourceKey(file)) || !QFileInfo(file).isFile()) {
            missing.append(file);
            wanted.insert(QFileInfo(file).fileName().toCaseFolded());
        }
    }
    if (missing.isEmpty()) {
        QMessageBox::information(window_,tr("重连素材"),tr("工程中的素材和调色文件均存在。"));
        return;
    }
    const auto root = QFileDialog::getExistingDirectory(window_,tr("选择素材所在的目录（将搜索子目录）"));
    if (root.isEmpty()) return;
    QHash<QString,QStringList> found;
    if (!runTask(window_,tr("正在查找缺失素材…"),[&](const Stop &stop) {
        QDirIterator it(root,QDir::Files | QDir::Readable | QDir::NoSymLinks,QDirIterator::Subdirectories);
        while (!stop.load() && it.hasNext()) {
            it.next();
            const auto key = it.fileName().toCaseFolded();
            if (wanted.contains(key)) found[key].append(it.filePath());
        }
    })) return;
    QHash<QString,QString> candidates;
    for (const auto &old : std::as_const(missing)) {
        const auto choices = found.value(QFileInfo(old).fileName().toCaseFolded());
        QString path;
        if (choices.size() == 1 && !used.contains(choices.first().toCaseFolded())) {
            path = choices.first();
        } else {
            const QString title = choices.isEmpty() ? tr("未找到同名文件，选择新位置或取消跳过") :
                                                       tr("同名文件冲突，选择新位置或取消跳过");
            path = QFileDialog::getOpenFileName(window_,title+"   "+QDir::toNativeSeparators(old),
                                                choices.isEmpty() ? root : choices.first());
        }
        if (path.isEmpty() || used.contains(path.toCaseFolded())) continue;
        candidates.insert(old,path);
        used.insert(path.toCaseFolded());
    }
    QHash<QString,QString> valid;
    QHash<QString,Media> resolved;
    QStringList failures;
    if (!candidates.isEmpty() && !runTask(window_,tr("正在核对素材类型、尺寸和时长…"),[&](const Stop &stop){
        for (auto it = candidates.cbegin(); it != candidates.cend() && !stop.load(); ++it) {
            const auto key=resourceKey(it.key());
            const auto matches=originals.value(key);
            bool ok = false;
            if (matches.isEmpty()) {
                ok = QFileInfo(it.key()).suffix().compare(QFileInfo(it.value()).suffix(),Qt::CaseInsensitive) == 0;
            } else {
                const auto result = readMedia(it.value());
                const auto &media = result.media;
                ok=result.error.isEmpty();
                for (const auto &old:matches) {
                    if (old.estimated) {
                        ok=ok && old.kind==media.kind && (!needsAudio.contains(key) || media.hasAudio) &&
                            (media.kind==MediaKind::Image || media.durationMs>=requiredUntil.value(key));
                        continue;
                    }
                    ok=ok && old.kind==media.kind &&
                        old.width==media.width && old.height==media.height &&
                        old.hasAudio==media.hasAudio &&
                        (old.kind==MediaKind::Image || old.durationMs==media.durationMs);
                }
                if (ok) resolved.insert(key,media);
            }
            if (ok) valid.insert(it.key(),it.value());
            else failures << QFileInfo(it.key()).fileName();
        }
    })) return;
    if (valid.isEmpty()) {
        QMessageBox::warning(window_,tr("未能重连"),tr("没有与原始素材参数匹配的文件。\n")+failures.mid(0,8).join("\n"));
        return;
    }
    QMessageBox confirm(QMessageBox::Question,tr("确认重连素材"),
        tr("将重连 %1 个文件，仍有 %2 个文件缺失。请在详细信息中核对新位置。")
            .arg(valid.size()).arg(missing.size()-valid.size()),
        QMessageBox::Yes | QMessageBox::Cancel,window_);
    QStringList details;
    for (auto it = valid.cbegin(); it != valid.cend(); ++it)
        details << QDir::toNativeSeparators(it.key()) + "  →  " + QDir::toNativeSeparators(it.value());
    if (!failures.isEmpty()) details << tr("以下素材参数不匹配") << failures;
    confirm.setDetailedText(details.join("\n"));
    if (confirm.exec() != QMessageBox::Yes) return;
    Project next = p;
    mapResources(next,valid,resolved);
    QString error;
    if (next.serialize("relink.lcproj",error).isEmpty()) {
        QMessageBox::warning(window_,tr("未能重连"),error);
        return;
    }
    emit relinked(next);
}

void ProjectTools::pack(const Project &input,bool usedOnly)
{
    Project p=input;
    editSequences(p,[&](Project &sequence) {
        QSet<QString> used;
        for (const auto &c:std::as_const(sequence.clips))
            if (!c.isText()) used.insert(resourceKey(c.media.path));
        // Offline unused entries must never prevent archiving a playable timeline.
        return sequence.library.removeIf([&](const Media &m){
            return !used.contains(resourceKey(m.path)) && (usedOnly || !QFileInfo(m.path).isFile());
        })>0;
    });
    const auto root = QFileDialog::getExistingDirectory(window_,tr("选择工程包存放目录（将创建独立子目录）"));
    if (root.isEmpty()) return;
    const auto target = QDir(root).filePath("LumaCut-" + uniqueName().left(23));
    const auto files = resources(p);
    qint64 bytes=0;
    for (const auto &file:files) bytes+=QFileInfo(file).size();
    QStorageInfo disk(root);
    if (disk.isValid() && disk.bytesAvailable()>=0 && bytes>disk.bytesAvailable()) {
        QMessageBox::warning(window_,tr("空间不足"),tr("打包至少需要 %1 MB。").arg(bytes/1048576+1));
        return;
    }
    QString error;
    bool finished = false;
    runTask(window_,tr("正在复制素材和调色文件，完成后将写入工程…"),[&](const Stop &stop){
        QTemporaryDir stage(QDir(root).filePath(".lumacut-XXXXXX"));
        if (!stage.isValid() || !QDir(stage.path()).mkdir("media")) {
            error = tr("无法创建临时目录，请检查写入权限和剩余磁盘空间。");
            return;
        }
        QHash<QString,QString> paths;
        QByteArray buffer(1024*1024,Qt::Uninitialized);
        for (const auto &path : files) {
            if (stop.load()) return;
            const auto name = QString("media/%1-").arg(paths.size()+1,4,10,QLatin1Char('0')) + QFileInfo(path).fileName();
            const auto dest = stage.filePath(name);
            QFile in(path), out(dest);
            if (!QFileInfo(path).isFile() || !in.open(QIODevice::ReadOnly)) {
                error = tr("找不到素材或无法读取，请先重连。\n")+path;
                return;
            }
            if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
                error = out.errorString()+"\n"+path;
                return;
            }
            const auto size = in.size();
            while (!stop.load()) {
                const auto read = in.read(buffer.data(),buffer.size());
                if (read < 0) { error = in.errorString()+"\n"+path; return; }
                if (!read) break;
                if (out.write(buffer.constData(),read) != read) { error = out.errorString()+"\n"+path; return; }
            }
            if (stop.load()) return;
            if (!out.flush() || out.size() != size) {
                error = tr("文件复制不完整。\n")+path;
                return;
            }
            paths.insert(path,dest);
        }
        if (stop.load()) return;
        Project copy = p;
        mapResources(copy,paths);
        const auto projectFile = stage.filePath("LumaCut.lcproj");
        if (!copy.save(projectFile,error)) return;
        Project check;
        if (!check.load(projectFile,error) || stop.load()) return;
        if (!QDir().rename(stage.path(),target)) {
            error = tr("无法完成工程包，请确认目标名称未被占用。");
            return;
        }
        stage.setAutoRemove(false);
        finished = true;
    });
    if (finished) {
        QMessageBox::information(window_,tr("工程打包完成"),tr("工程和 %1 个文件已复制到\n%2")
                                 .arg(files.size()).arg(QDir::toNativeSeparators(target)));
    } else if (!error.isEmpty()) {
        QMessageBox::warning(window_,tr("工程打包失败"),error);
    }
}
