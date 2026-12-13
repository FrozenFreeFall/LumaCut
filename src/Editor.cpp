#include "Editor.h"
#include "Exporter.h"
#include "MediaReader.h"
#include "Preview.h"
#include "Style.h"
#include "Timeline.h"

#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressDialog>
#include <QPushButton>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrentRun>
#include <functional>
#include <memory>

namespace {
struct EditCommand : QUndoCommand {
    std::function<void()> forward, backward;
    EditCommand(const QString &label, std::function<void()> redo, std::function<void()> undo)
        : QUndoCommand(label), forward(std::move(redo)), backward(std::move(undo)) {}
    void undo() override { backward(); }
    void redo() override { forward(); }
};
struct Batch {
    QVector<MediaResult> items;
    int remaining = 0;
};

QStringList localPaths(const QMimeData *mime) {
    QStringList paths;
    for (const auto &url : mime->urls())
        if (url.isLocalFile()) paths << url.toLocalFile();
    return paths;
}
}

void Editor::change(Project next, int index, qint64 position, const QString &label) {
    // Qt containers share their data between history entries until an edit detaches it.
    history.push(new EditCommand(label,
        [this, next = std::move(next), index, position] { apply(next, index, position); },
        [this, before = project, index = selected, pos = preview->position()] { apply(before, index, pos); }));
    notice(label);
}

void Editor::apply(const Project &next, int index, qint64 position) {
    const bool libraryChanged = project.library.constData() != next.library.constData();
    project = next;
    if (libraryChanged) rebuildLibrary();
    const QSize size(project.width, project.height);
    if (canvas->findData(size) < 0) canvas->addItem(QString("%1 × %2").arg(size.width()).arg(size.height()), size);
    if (fps->findData(project.fps) < 0) fps->addItem(QString("%1 fps").arg(project.fps), project.fps);
    canvas->setCurrentIndex(canvas->findData(size));
    fps->setCurrentIndex(fps->findData(project.fps));
    timeline->setProject(project);
    if (libraryChanged) {
        for (const auto &media : std::as_const(project.library)) {
            const auto image = posters.constFind(media.path);
            if (image != posters.cend()) timeline->setThumbnail(media.path, *image);
        }
    }
    select(index);
    totalTime->setText("/ " + timeCode(project.duration()));
    preview->setProject(project, qBound<qint64>(0, position, project.duration()));
    updatePosition(preview->position());
}

void Editor::select(int index) {
    selected = index >= 0 && index < project.clips.size() ? index : -1;
    timeline->setSelection(selected);
    refreshInspector();
    updateActions();
}

void Editor::updateActions() {
    const bool active = !project.clips.isEmpty();
    copy->setEnabled(selected >= 0);
    remove->setEnabled(selected >= 0);
    split->setEnabled(active);
    play->setEnabled(active);
    add->setEnabled(library->currentRow() >= 0);
    render->setEnabled(active && !importing && !exporter->isRunning());
    importBtn->setEnabled(!importing);
}

void Editor::updateTitle() {
    const QString title = projectPath.isEmpty() ? QStringLiteral("未命名工程") : QFileInfo(projectPath).completeBaseName();
    name->setText(title + (history.isClean() ? "" : "  •"));
    setWindowTitle(name->text() + "  —  LumaCut");
}

void Editor::notice(const QString &text) {
    message->setText("  " + text.simplified());
    message->setToolTip(text);
}

void Editor::updatePosition(qint64 ms) {
    currentTime->setText(timeCode(ms));
    timeline->setPosition(ms);
}

void Editor::seek(qint64 ms) {
    ms = qBound<qint64>(0, ms, project.duration());
    const int index = project.indexAt(ms);
    if (index != selected) select(index);
    preview->seek(ms);
}

void Editor::refreshInspector() {
    properties->setVisible(selected >= 0);
    noSelection->setVisible(selected < 0);
    if (selected < 0) return;
    const Clip &c = project.clips.at(selected);
    const QString file = QFileInfo(c.media.path).fileName();
    clipName->setText(file);
    clipName->setToolTip(c.media.path);
    clipInfo->setText(QString("%1 × %2   ·   %3").arg(c.media.width).arg(c.media.height).arg(timeCode(c.duration())));
    start->setMaximum(c.media.durationMs / 1000.);
    end->setMaximum(c.media.durationMs / 1000.);
    start->setValue(c.inMs / 1000.);
    end->setValue(c.outMs / 1000.);
    speed->setValue(c.speed);
    volume->setEnabled(c.media.hasAudio);
    volume->setValue(c.volume * 100);
    volume->setToolTip(c.media.hasAudio ? "设为 0 即可静音" : "此素材没有音轨");
    caption->setText(c.caption);
}

void Editor::applySettings() {
    Project next = project;
    const auto size = canvas->currentData().toSize();
    next.width = size.width();
    next.height = size.height();
    next.fps = fps->currentData().toInt();
    if (size == QSize(project.width, project.height) && next.fps == project.fps) return;
    change(next, selected, preview->position(), "已更新画布和导出帧率");
}

void Editor::applyProperties() {
    if (selected < 0) return;
    Project next = project;
    Clip &clip = next.clips[selected];
    const qint64 a = qRound64(start->value() * 1000), b = qRound64(end->value() * 1000);
    const bool trimmed = a != clip.inMs || b != clip.outMs;
    if (trimmed && !next.trim(selected, a, b)) {
        refreshInspector();
        notice("入点应早于出点，片段至少保留 0.1 秒。");
        return;
    }
    if (!trimmed && clip.speed == speed->value() && clip.volume == volume->value() / 100. &&
        clip.caption == caption->text()) return;
    const qint64 offset = preview->position() - project.startOf(selected);
    const qint64 source = project.clips.at(selected).inMs + qRound64(offset * clip.speed);
    clip.speed = speed->value();
    clip.volume = volume->value() / 100.;
    clip.caption = caption->text();
    const qint64 local = qBound<qint64>(0, qRound64((source - clip.inMs) / clip.speed), clip.duration()-1);
    change(next, selected, next.startOf(selected) + local, "已更新片段属性");
}

void Editor::append(int row) {
    if (row < 0 || row >= project.library.size()) return;
    const auto &media = project.library.at(row);
    Project next = project;
    next.clips.append(Clip{media, 0, media.durationMs, 1, 1, {}});
    change(next, int(project.clips.size()), project.duration(), "已追加片段");
}

void Editor::duplicate() {
    if (selected < 0) return;
    Project next = project;
    next.clips.insert(selected+1, project.clips.at(selected));
    change(next, selected+1, next.startOf(selected+1), "已复制片段");
}

void Editor::removeClip() {
    if (selected < 0) return;
    Project next = project;
    next.clips.removeAt(selected);
    const int index = qMin(selected, int(next.clips.size())-1);
    change(next, index, next.startOf(index), "已从时间线移除片段，原素材保留在素材库中");
}

void Editor::moveClip(int from, int to) {
    if (from < 0 || to < 0 || from >= project.clips.size() || to >= project.clips.size() || from == to) return;
    Project next = project;
    next.clips.move(from, to);
    change(next, to, next.startOf(to), "已调整片段顺序");
}

void Editor::trimClip(int index, qint64 inMs, qint64 outMs) {
    Project next = project;
    if (!next.trim(index, inMs, outMs)) return;
    const bool left = inMs != project.clips.at(index).inMs;
    change(next, index, left ? next.startOf(index) : next.startOf(index+1)-1, "已裁剪片段");
}

void Editor::splitAtCursor() {
    const qint64 position = preview->position();
    Project next = project;
    if (!next.split(position)) {
        notice("请将播放头移到片段内部，切点两侧原片各需至少 0.1 秒。");
        return;
    }
    const int index = project.indexAt(position) + 1;
    change(next, index, next.startOf(index), "已在播放头处分割");
}

void Editor::rebuildLibrary() {
    library->clear();
    for (const auto &media : std::as_const(project.library)) {
        const QIcon icon = posters.contains(media.path) ? QIcon(QPixmap::fromImage(posters.value(media.path)))
                                                       : glyph(Symbol::Film, QColor("#78aeab"));
        const QString title = QFileInfo(media.path).fileName();
        auto *item = new QListWidgetItem(icon, title + "\n" + timeCode(media.durationMs).section('.', 0, 0), library);
        item->setToolTip(media.path);
    }
    count->setText(QString::number(library->count()));
    if (library->count()) library->setCurrentRow(library->count()-1);
}

void Editor::storePoster(const QString &path, const QImage &image) {
    if (image.isNull()) return;
    posters.insert(path, image);
    timeline->setThumbnail(path, image);
    const int i = project.mediaIndex(path);
    if (i >= 0 && i < library->count()) library->item(i)->setIcon(QIcon(QPixmap::fromImage(image)));
}

void Editor::requestPosters() {
    for (const auto &m : std::as_const(project.library)) {
        if (!QFileInfo(m.path).isFile()) continue;
        auto *job = new QFutureWatcher<QImage>(this);
        connect(job, &QFutureWatcher<QImage>::finished, this, [this, job, path=m.path, id=generation] {
            if (id == generation) storePoster(path, job->result());
            job->deleteLater();
        });
        job->setFuture(QtConcurrent::run(&pool, [m]{ return readPoster(m); }));
    }
}

void Editor::addFiles() {
    if (importing) return;
    const auto paths = QFileDialog::getOpenFileNames(this, "导入本地视频", {},
        "视频文件 (*.mp4 *.mov *.mkv *.avi *.m4v *.webm *.ts *.mts *.wmv *.flv);;所有文件 (*)");
    importFiles(paths);
}

void Editor::importFiles(QStringList paths) {
    if (paths.isEmpty()) return;
    if (importing) return notice("正在读取素材，请等本次导入完成。");
    importing = true;
    updateActions();
    auto batch = std::make_shared<Batch>();
    batch->items.resize(paths.size());
    batch->remaining = int(paths.size());
    notice(QString("正在读取 %1 个视频…").arg(paths.size()));
    // Finish in any order, then commit a single undoable import in selection order.
    for (int i = 0; i < paths.size(); ++i) {
        const QString path = QFileInfo(paths.at(i)).absoluteFilePath();
        auto *job = new QFutureWatcher<MediaResult>(this);
        connect(job, &QFutureWatcher<MediaResult>::finished, this, [this, batch, job, i] {
            batch->items[i] = job->result();
            job->deleteLater();
            if (--batch->remaining) {
                notice(QString("正在读取素材   %1 / %2").arg(batch->items.size() - batch->remaining).arg(batch->items.size()));
                return;
            }
            importing = false;
            Project next = project;
            const auto oldCount = project.clips.size();
            QStringList errors;
            for (const auto &result : std::as_const(batch->items)) {
                const auto &m = result.media;
                if (!result.error.isEmpty()) {
                    errors << QFileInfo(m.path).fileName() + "  " + result.error;
                    continue;
                }
                storePoster(m.path, result.poster);
                int idx = next.mediaIndex(m.path);
                if (idx < 0) {
                    idx = int(next.library.size());
                    next.library.append(m);
                }
                const auto &media = next.library.at(idx);
                next.clips.append(Clip{media, 0, media.durationMs, 1, 1, {}});
            }
            if (next.clips.size() > oldCount) {
                change(next, int(oldCount), project.duration(),
                    QString("已添加 %1 个片段  ·  拖动片段调整顺序，拖动边缘裁剪").arg(next.clips.size() - oldCount));
            }
            updateActions();
            if (!errors.isEmpty()) {
                notice(QString("%1 个文件导入失败").arg(errors.size()));
                QMessageBox::warning(this, "部分素材无法读取", errors.mid(0, 6).join("\n"));
            }
        });
        job->setFuture(QtConcurrent::run(&pool, [path]{ return readMedia(path); }));
    }
}

void Editor::resetProject(const Project &next, const QString &path) {
    ++generation;
    pool.clear();
    for (auto it = posters.cbegin(); it != posters.cend(); ++it) timeline->setThumbnail(it.key(), {});
    posters.clear();
    projectPath = path;
    history.clear();
    apply(next, next.clips.isEmpty() ? -1 : 0, 0);
    updateTitle();
    requestPosters();
    notice(path.isEmpty() ? "拖入视频开始剪辑    ·    Space 播放 / 暂停    ·    Ctrl+B 分割    ·    Ctrl+S 保存"
                          : "工程已打开    ·    " + QDir::toNativeSeparators(path));
}

void Editor::openFiles(const QStringList &paths) {
    if (paths.size() == 1 && paths.first().endsWith(".lcproj", Qt::CaseInsensitive))
        openProject(paths.first());
    else
        importFiles(paths);
}

void Editor::openProject(const QString &path) {
    if (path.isEmpty() || !mayReplace()) return;
    QString error;
    Project next;
    if (!next.load(path, error)) {
        QMessageBox::warning(this, "打开失败", error);
        return;
    }
    QStringList missing;
    for (const auto &m : std::as_const(next.library))
        if (!QFileInfo(m.path).isFile()) missing << m.path;
    resetProject(next, QFileInfo(path).absoluteFilePath());
    if (!missing.isEmpty()) QMessageBox::warning(this, "素材离线",
        "请将素材恢复到以下位置后重新打开工程。\n" + missing.mid(0,8).join("\n"));
}

bool Editor::save(bool saveAs) {
    if (auto *focus = QApplication::focusWidget(); focus && properties->isAncestorOf(focus))
        focus->clearFocus();
    QString path = projectPath;
    if (saveAs || path.isEmpty()) {
        path = QFileDialog::getSaveFileName(this, "保存工程", path.isEmpty() ? "未命名工程.lcproj" : path,
                                            "LumaCut 工程 (*.lcproj)");
        if (path.isEmpty()) return false;
        if (!path.endsWith(".lcproj", Qt::CaseInsensitive)) {
            path += ".lcproj";
            if (QFileInfo::exists(path) && QMessageBox::question(this, "覆盖确认", "是否替换已有工程？\n"+path)
                != QMessageBox::Yes) return false;
        }
    }
    QString error;
    if (!project.save(path, error)) {
        QMessageBox::warning(this, "保存失败", error);
        return false;
    }
    projectPath = path;
    history.setClean();
    updateTitle();
    notice("工程已保存    ·    " + QDir::toNativeSeparators(path));
    return true;
}

bool Editor::mayReplace() {
    if (auto *focus = QApplication::focusWidget(); focus && properties->isAncestorOf(focus))
        focus->clearFocus();
    if (exporter->isRunning() || importing) {
        notice("请等当前任务完成，或先取消导出。");
        return false;
    }
    preview->pause();
    if (history.isClean()) return true;
    QMessageBox question(QMessageBox::Question, "保存更改", "是否保存当前工程的更改？",
                         QMessageBox::NoButton, this);
    auto *yes = question.addButton("保存", QMessageBox::AcceptRole);
    auto *discard = question.addButton("不保存", QMessageBox::DestructiveRole);
    question.addButton("取消", QMessageBox::RejectRole);
    question.setDefaultButton(yes);
    question.exec();
    return question.clickedButton() == discard || (question.clickedButton() == yes && save());
}

void Editor::startExport() {
    if (auto *focus = QApplication::focusWidget(); focus && properties->isAncestorOf(focus))
        focus->clearFocus();
    if (project.clips.isEmpty() || importing || exporter->isRunning()) return;
    preview->pause();
    const QString ffmpeg = toolPath("ffmpeg");
    if (ffmpeg.isEmpty()) {
        QMessageBox::warning(this, "无法导出", "请将 ffmpeg.exe 放在程序目录或加入 PATH。");
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle("导出视频");
    auto *form = new QFormLayout(&dialog);
    form->setContentsMargins(24,20,24,20);
    form->setSpacing(16);
    form->addRow("画面", new QLabel(QString("%1 × %2    ·    %3 fps").arg(project.width).arg(project.height).arg(project.fps)));
    form->addRow("格式", new QLabel("MP4    ·    H.264 / AAC"));
    form->addRow("时长", new QLabel(timeCode(project.duration())));
    auto *encoder = new QComboBox;
    encoder->addItem("CPU 软件编码   ·   x264", "libx264");
    encoder->addItem("NVIDIA   ·   NVENC", "h264_nvenc");
    encoder->addItem("Intel   ·   Quick Sync", "h264_qsv");
    encoder->addItem("AMD   ·   AMF", "h264_amf");
    form->addRow("编码器", encoder);
    auto *buttons = new QDialogButtonBox;
    buttons->addButton("取消", QDialogButtonBox::RejectRole);
    buttons->addButton("选择保存位置", QDialogButtonBox::AcceptRole);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
    if (!dialog.exec()) return;
    const QString base = projectPath.isEmpty() ? "未命名视频" : QFileInfo(projectPath).completeBaseName();
    const QDir movies(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation));
    QString out = QFileDialog::getSaveFileName(this, "选择保存位置", movies.filePath(base+".mp4"), "MP4 视频 (*.mp4)");
    if (out.isEmpty()) return;
    if (!out.endsWith(".mp4", Qt::CaseInsensitive)) {
        out += ".mp4";
        if (QFileInfo::exists(out) && QMessageBox::question(this, "覆盖确认", "是否替换已有文件？\n"+out)
            != QMessageBox::Yes) return;
    }
    progress = new QProgressDialog("正在导出 " + QFileInfo(out).fileName(), "取消导出", 0, 100, this);
    progress->setWindowTitle("导出视频");
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumWidth(360);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    connect(progress, &QProgressDialog::canceled, exporter, &Exporter::cancel);
    connect(exporter, &Exporter::progress, progress, &QProgressDialog::setValue);
    connect(exporter, &Exporter::finished, progress, [this](bool ok, const QString &info){
        const bool cancelled = progress->wasCanceled();
        progress->hide();
        progress->deleteLater();
        progress = nullptr;
        updateActions();
        notice(info);
        if (ok) QMessageBox::information(this, "导出完成", info);
        else if (!cancelled) QMessageBox::warning(this, "导出失败", info);
    });
    exporter->start(project, out, ffmpeg, encoder->currentData().toString());
    updateActions();
    progress->show();
}

void Editor::closeEvent(QCloseEvent *event) {
    if (mayReplace()) event->accept();
    else event->ignore();
}
void Editor::dragEnterEvent(QDragEnterEvent *event) {
    if (!localPaths(event->mimeData()).isEmpty()) event->acceptProposedAction();
}
void Editor::dropEvent(QDropEvent *event) {
    openFiles(localPaths(event->mimeData()));
    event->acceptProposedAction();
}

void Editor::keyPressEvent(QKeyEvent *e) {
    if (e->matches(QKeySequence::Undo)) return history.undo();
    if (e->matches(QKeySequence::Redo) || (e->key() == Qt::Key_Y && e->modifiers() == Qt::ControlModifier))
        return history.redo();
    if (e->modifiers() == Qt::ControlModifier) {
        if (e->key() == Qt::Key_B) return splitAtCursor();
        if (e->key() == Qt::Key_D) return duplicate();
    }
    if (e->modifiers() == Qt::NoModifier) {
        switch (e->key()) {
        case Qt::Key_Delete: return removeClip();
        case Qt::Key_Space: if (!e->isAutoRepeat()) preview->togglePlayback(); return;
        case Qt::Key_Home: return seek(0);
        case Qt::Key_End: return seek(project.duration());
        case Qt::Key_Left: case Qt::Key_Right:
            preview->pause();
            return seek(preview->position() + (e->key() == Qt::Key_Left ? -1 : 1) * qRound64(1000.0 / project.fps));
        }
    }
    QMainWindow::keyPressEvent(e);
}
