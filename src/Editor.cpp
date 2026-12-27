#include "Editor.h"
#include "EditOps.h"
#include "ExportDialog.h"
#include <QLockFile>
#include "ProjectTools.h"
#include <QCheckBox>
#include <QFileInfo>
#include <QDirIterator>
#include <QTimer>
#include <QInputDialog>
#include <algorithm>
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
    ++liveRevision;
    const bool libraryChanged = project.library.constData() != next.library.constData();
    project = next;
    for (int i=0;i<project.clips.size();++i) {
        const auto &c=project.clips.at(i);
        if (c.track<9) continue;
        const bool audio=project.trackKind(c.track)==2;
        if (c.audioLane!=audio) project.clips[i].audioLane=audio;
    }
    if (libraryChanged) rebuildLibrary();
    updateUsage();
    const QSize size(project.width, project.height);
    if (canvas->findData(size) < 0) canvas->addItem(QString("%1 × %2").arg(size.width()).arg(size.height()), size);
    if (fps->findData(project.fps) < 0) fps->addItem(QString("%1 fps").arg(project.fps), project.fps);
    canvas->setCurrentIndex(canvas->findData(size));
    fps->setCurrentIndex(fps->findData(project.fps));
    timeline->setProject(project);
    if (libraryChanged)
        for (const auto &m : std::as_const(project.library)) analyze(m);
    if (libraryChanged) {
        for (const auto &media : std::as_const(project.library)) {
            const auto image = posters.constFind(media.path);
            if (image != posters.cend()) timeline->setThumbnail(media.path, *image);
        }
    }
    select(index);
    totalTime->setText("/ " + timeCode(project.duration()));
    preview->setProject(project,qBound<qint64>(0,position,project.duration()),quality->currentData().toInt());
    if (libraryChanged && quality->currentData().toInt()>1) requestProxy(quality->currentData().toInt());
    updatePosition(preview->position());
}

void Editor::select(int index) {
    selected = index >= 0 && index < project.clips.size() ? index : -1;
    timeline->setSelection(selected);
    preview->selectLayer(selected);
    refreshInspector();
    updateActions();
}

void Editor::updateActions() {
    const bool active = !project.clips.isEmpty();
    copy->setEnabled(editable(selected));
    remove->setEnabled(editable(selected));
    split->setEnabled(active);
    play->setEnabled(active);
    add->setEnabled(library->currentRow() >= 0);
    render->setEnabled(active && !importing && !exporting);
    importBtn->setEnabled(!importing);
}

void Editor::updateTitle() {
    const QString title = projectPath.isEmpty() ? QStringLiteral("未命名工程") : QFileInfo(projectPath).completeBaseName();
    name->setText((sharedProject?QString("只读 · "):QString()) + title + (history.isClean() ? "" : "  •"));
    setWindowTitle(title + "[*]" + (sharedProject ? "  ·  只读" : "") + "  —  LumaCut");
    setWindowModified(!history.isClean());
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
    if (index!=selected && !(selected>=0 && project.clips.at(selected).track &&
        ms>=project.startOf(selected) && ms<project.startOf(selected)+project.clips.at(selected).duration()))
        select(index);
    preview->seek(ms);
}

void Editor::refreshInspector() {
    properties->setVisible(selected >= 0);
    noSelection->setVisible(selected < 0);
    if (selected < 0) return;
    const Clip &c = project.clips.at(selected);
    const QString file = QFileInfo(c.media.path).fileName();
    properties->setEnabled(editable(selected));
    clipName->setText(c.isText()?c.caption.simplified():file);
    clipName->setToolTip(c.media.path);
    clipInfo->setText((c.isAudio() || c.isText()?project.tracks[c.track].name:
        QString("%1 × %2").arg(c.media.width).arg(c.media.height))+"   ·   "+timeCode(c.duration()));
    offsetBox->setEnabled(c.track!=0);
    offsetBox->setValue(project.startOf(selected)/1000.);
    start->setEnabled(!c.isText() && !c.isImage() && !c.freeze);
    start->setMaximum((c.isText() || c.isImage())?604800.:c.media.durationMs / 1000.);
    end->setMaximum((c.isText() || c.isImage() || c.freeze)?604800.:c.media.durationMs/1000.);
    speed->setEnabled(!c.isText() && !c.isImage() && !c.freeze);
    start->setValue(c.inMs / 1000.);
    end->setValue(c.outMs / 1000.);
    speed->setValue(c.speed);
    volume->setEnabled(c.media.hasAudio && !c.freeze && c.keys.isEmpty());
    volume->setValue(c.volume * 100);
    volume->setToolTip(!c.keys.isEmpty()?"在关键帧面板调整音量":c.media.hasAudio ? "设为 0 即可静音" : "此素材没有音轨");
    caption->setEnabled(!c.isText() && !c.isAudio());
    caption->setText(c.isText()?QString():c.caption);
    caption->setPlaceholderText(c.isText()?"用「文字样式」编辑独立字幕":"输入片段字幕，回车确认");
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
    if (!editable(selected)) return;
    Project next = project;
    Clip &clip = next.clips[selected];
    const qint64 a = qRound64(start->value() * 1000), b = qRound64(end->value() * 1000);
    const bool trimmed = a != clip.inMs || b != clip.outMs;
    if (trimmed && !next.trim(selected, a, b)) {
        refreshInspector();
        notice("入点应早于出点，片段至少保留一个工程帧。");
        return;
    }
    const auto nextStart=qRound64(offsetBox->value()*1000);
    const bool shifted=clip.track && nextStart!=clip.startMs;
    if (shifted) clip.startMs=nextStart;
    const bool speedChanged=qRound64(clip.speed*100)!=qRound64(speed->value()*100);
    const bool gainChanged=qRound64(clip.volume*100)!=qRound64(volume->value());
    if (!shifted && !trimmed && !speedChanged && !gainChanged &&
        (clip.isText() || clip.caption == caption->text())) return;
    const qint64 offset = preview->position() - project.startOf(selected);
    const auto &old=project.clips.at(selected);
    const auto source=old.reverse?old.outMs-qRound64(offset*old.speed):old.inMs+qRound64(offset*old.speed);
    if (speedChanged) clip.setSpeed(speed->value());
    if (gainChanged) clip.volume = volume->value() / 100.;
    if (!clip.isText()) clip.caption = caption->text();
    const auto delta=clip.reverse?clip.outMs-source:source-clip.inMs;
    const qint64 local = qBound<qint64>(0,qRound64(delta/clip.speed),clip.duration()-1);
    int focus=selected;
    if (!clip.track && speedChanged) EditOps::remapFollowers(project,next);
    else if (trimmed) focus=EditOps::followTrim(project,next,selected);
    change(next, focus, next.startOf(focus) + local, "已更新片段属性");
}


bool Editor::editable(int i) const {
    return i>=0 && i<project.clips.size() && !project.tracks[project.clips[i].track].locked;
}
QVector<int> Editor::selection() const {
    auto ids=timeline->selectedIndices();
    if (ids.isEmpty() && selected>=0) ids.append(selected);
    std::sort(ids.begin(),ids.end());
    return ids;
}

void Editor::append(int row) { insertMedia(row,-1,-1); }
void Editor::duplicate() {
    if (!editable(selected)) return;
    const auto ids=selection();
    qint64 end=0;
    auto items=EditOps::extract(project,ids,&end);
    Project next=project;
    const int first=EditOps::paste(next,items,end);
    if (first<0) return notice("请检查锁定轨道与主轨插入位置");
    change(next,first,next.startOf(first),"已按时间线位置复制片段");
}
void Editor::copySelection(bool cut) {
    const auto ids=selection();
    if (ids.isEmpty()) return;
    if (cut) for (int i : ids) if (!editable(i)) return notice("请先解锁选中轨道");
    clipboard=EditOps::extract(project,ids);
    clipboardKinds.clear();
    for (const auto &c:std::as_const(clipboard)) clipboardKinds << project.trackKind(c.track);
    copiedAttributes=project.clips.at(selected>=0 ? selected : ids.first());
    if (cut) removeClip(); else notice("已复制片段及属性，可在播放头位置粘贴");
}
void Editor::paste() {
    if (clipboard.isEmpty()) return;
    auto next=project;
    for (int i=0;i<clipboard.size();++i) {
        const auto &c=clipboard.at(i);
        if (next.trackKind(c.track)!=clipboardKinds.at(i)) return notice("请先建立与原片段类型一致的目标轨道");
        if (!c.isText()) {
            const auto idx=next.mediaIndex(c.media.path);
            if (idx<0) next.library.append(c.media);
            else if (next.library.at(idx).durationMs!=c.media.durationMs)
                return notice("素材时长已改变，请重新复制");
        }
    }
    const int first=EditOps::paste(next,clipboard,preview->position());
    if (first<0) return notice("请检查锁定轨道与主轨插入位置");
    change(next,first,next.startOf(first),"已粘贴片段");
    requestPosters();
}
void Editor::removeClip() {
    const auto ids=selection();
    if (ids.isEmpty()) return;
    Project next=project;
    const auto times=EditOps::starts(project);
    QVector<QPair<qint64,qint64>> ranges;
    QSet<int> remove;
    qint64 startMs=project.duration();
    for (int i:ids) {
        if (!editable(i)) return notice("请先解锁选中轨道");
        const auto &clip=project.clips.at(i);
        startMs=qMin(startMs,times[i]);
        if (clip.track || !project.ripple) remove.insert(i);
        else if (!ranges.isEmpty() && ranges.last().second==times[i]) ranges.last().second+=clip.duration();
        else ranges << qMakePair(times[i],times[i]+clip.duration());
    }
    next.clips.clear();
    for (int i=0;i<project.clips.size();++i) if (!remove.contains(i)) next.clips << project.clips.at(i);
    auto lanes=EditOps::followers(project);
    lanes.insert(0);
    for (auto it=ranges.crbegin();it!=ranges.crend();++it) EditOps::eraseRange(next,it->first,it->second,lanes);
    const int index=qMin(ids.first(),int(next.clips.size())-1);
    change(next,index,qMin(startMs,next.duration()),ranges.isEmpty() ? "已移除片段，保留原文件" : "已联动删除，并合拢参与波纹的轨道");
}
void Editor::moveClip(int from, int to) {
    if (from < 0 || to < 0 || from >= project.clips.size() || to >= project.clips.size() || from == to) return;
    Project next = project;
    if (!editable(from) || !editable(to)) return;
    next.clips.move(from, to);
    EditOps::remapFollowers(project,next,{from});
    change(next, to, next.startOf(to), "已调整片段顺序");
}

void Editor::trimClip(int index, qint64 inMs, qint64 outMs) {
    Project next = project;
    if (!next.trim(index, inMs, outMs)) return;
    const bool left = inMs != project.clips.at(index).inMs;
    index=EditOps::followTrim(project,next,index,left);
    change(next, index, left ? next.startOf(index) : next.startOf(index)+next.clips.at(index).duration()-1, "已裁剪片段");
}

void Editor::splitAtCursor() {
    const qint64 position = preview->position();
    Project next = project;
    const int active=selected>=0 && project.clips.at(selected).track ? selected : project.indexAt(position);
    if (active>=0 && !project.clips.at(active).linkId.isEmpty()) {
        if (position<=project.startOf(active) || position>=project.startOf(active)+project.clips.at(active).duration())
            return notice("请将播放头移到关联片段内部");
        const QString link=project.clips.at(active).linkId;
        const QString right=EditOps::newId();
        const auto times=EditOps::starts(project);
        int focus=-1;
        for (int i=int(project.clips.size())-1;i>=0;--i) {
            const auto &c=project.clips[i];
            if (c.linkId!=link) continue;
            if (project.tracks[c.track].locked) return notice("请先解锁关联的片段");
            if (times[i]>=position) {next.clips[i].linkId=right;continue;}
            if (times[i]+c.duration()<=position) continue;
            if (!next.split(position,i)) return notice("关联片段离切点过近，请至少保留一帧");
            next.clips[i+1].linkId=right;
            if (i==active) focus=i+1;
            else if (focus>=0) ++focus;
        }
        if (focus>=0) return change(next,focus,position,"已同步分割关联片段");
    }
    if (!next.split(position,active)) {
        notice("请将播放头移到片段内部，切点两侧各需至少一个工程帧。");
        return;
    }
    const int index = active + 1;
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
        item->setData(Qt::UserRole,media.path);
        if (!QFileInfo::exists(media.path)) item->setForeground(QColor("#ff8c86"));
    }
    filterLibrary();
}

void Editor::storePoster(const QString &path, const QImage &image) {
    if (image.isNull()) return;
    posters.insert(path, image);
    timeline->setThumbnail(path, image);
    for (int i=0;i<library->count();++i)
        if (library->item(i)->data(Qt::UserRole).toString()==path)
            library->item(i)->setIcon(QIcon(QPixmap::fromImage(image)));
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

namespace {
int place(Project &p,const Media &media,int track,qint64 ms) {
    Clip c;
    c.media=media;
    c.outMs=media.durationMs;
    c.track=track;
    return EditOps::place(p,c,ms);
}
}

Editor::~Editor() {
    stopped->store(true);
    cachePool.clear();
    pool.clear();
    disconnect(&history,nullptr,this,nullptr);
}
void Editor::recover() {tools->offerRecovery();}
void Editor::insertMedia(int row,int track,qint64 at) {
    auto *item=library->item(row);
    if (!item) return;
    int idx=project.mediaIndex(item->data(Qt::UserRole).toString());
    if (idx<0) return;
    auto next=project;
    int i=place(next,project.library.at(idx),track,at);
    if (i<0) return notice("目标轨道已锁定或不支持该素材");
    change(next,i,next.startOf(i),"已添加片段");
}

void Editor::analyze(const Media &m) {
    if (analyzing.contains(m.path) || !QFileInfo(m.path).isFile()) return;
    analyzing.insert(m.path);
    auto *job=new QFutureWatcher<MediaAnalysis>(this);
    connect(job,&QFutureWatcher<MediaAnalysis>::finished,this,[this,job,id=generation,path=m.path]{
        if (generation==id) {
            analyzing.remove(path);
            if (project.mediaIndex(path)>=0) {
                auto data=job->result();
                timeline->setThumbnails(path,data.frames);
                timeline->setWaveform(path,data.samples);
            }
        }
        job->deleteLater();
    });
    job->setFuture(QtConcurrent::run(&cachePool,[m,flag=stopped]{
        return analyzeMedia(m,[flag]{return flag->load();});
    }));
}

void Editor::addFiles(bool appendToTimeline) {
    if (importing) return;
    const auto paths=QFileDialog::getOpenFileNames(this,"导入素材",{},
        "影音、图片及字幕 (*.mp4 *.mov *.mkv *.avi *.m4v *.webm *.ts *.mts *.wmv *.flv *.jpg *.jpeg *.png *.webp *.bmp *.gif *.wav *.mp3 *.flac *.m4a *.aac *.ogg *.opus *.srt *.ass *.vtt *.lrc *.txt);;所有文件 (*)");
    importFiles(paths,appendToTimeline?-1:-2);
}
void Editor::importFolder() {
    const QString dir=QFileDialog::getExistingDirectory(this,"选择素材文件夹");
    if (dir.isEmpty()) return;
    QStringList files;
    QDirIterator it(dir,QString("*.mp4 *.mov *.avi *.mkv *.m4v *.webm *.jpg *.jpeg *.png *.gif *.bmp *.webp *.mp3 *.m4a *.aac *.wav *.flac *.ogg *.opus").split(' '),
                    QDir::Files,QDirIterator::Subdirectories);
    while (it.hasNext()) files<<it.next();
    files.sort(Qt::CaseInsensitive);
    if (files.isEmpty()) return notice("文件夹中没有找到支持的素材");
    importFiles(files,-2);
}
void Editor::importFiles(QStringList paths,int track,qint64 ms) {
    if (paths.isEmpty()) return;
    if (importing) return notice("正在读取素材，请等本次导入完成。");
    for (int i=0;i<paths.size();) {
        if (QStringList{"srt","vtt","ass","lrc","txt"}.contains(QFileInfo(paths[i]).suffix(),Qt::CaseInsensitive)) importSubtitles(paths.takeAt(i));
        else ++i;
    }
    if (paths.isEmpty()) return;
    importing=true;
    updateActions();
    auto batch=std::make_shared<Batch>();
    batch->items.resize(paths.size());
    batch->remaining=int(paths.size());
    notice(QString("正在读取 %1 个素材…").arg(paths.size()));
    for (int i=0;i<paths.size();++i) {
        const QString path=QFileInfo(paths.at(i)).absoluteFilePath();
        auto *job=new QFutureWatcher<MediaResult>(this);
        connect(job,&QFutureWatcher<MediaResult>::finished,this,[this,batch,job,i,track,ms]{
            batch->items[i]=job->result();
            job->deleteLater();
            if (--batch->remaining) {
                notice(QString("读取素材   %1 / %2").arg(batch->items.size()-batch->remaining).arg(batch->items.size()));
                return;
            }
            importing=false;
            auto next=project;
            int first=-1;
            QStringList errors;
            qint64 at=ms;
            for (const auto &r : std::as_const(batch->items)) {
                if (!r.error.isEmpty()) { errors<<QFileInfo(r.media.path).fileName()+"  "+r.error; continue; }
                storePoster(r.media.path,r.poster);
                int idx=next.mediaIndex(r.media.path);
                if (idx<0) {idx=int(next.library.size());next.library.append(r.media);}
                if (track==-2) continue;
                int pos=place(next,next.library.at(idx),track,at);
                if (pos<0) {errors<<QFileInfo(r.media.path).fileName()+"  轨道已锁定或类型不匹配";continue;}
                if (first<0) first=pos;
                if (at>=0) at=next.startOf(pos)+next.clips.at(pos).duration();
            }
            if (first>=0) change(next,first,next.startOf(first),"已添加到时间线");
            else if (next.library.size()!=project.library.size())
                change(next,selected,preview->position(),"已导入素材库，双击追加或拖到轨道");
            else notice("没有新增素材");
            updateActions();
            if (!errors.isEmpty()) QMessageBox::warning(this,"部分素材未能添加",errors.mid(0,8).join("\n"));
        });
        job->setFuture(QtConcurrent::run(&pool,[path]{return readMedia(path);}));
    }
}
void Editor::resetProject(const Project &next, const QString &path) {
    stopped->store(true);
    stopped=std::make_shared<std::atomic_bool>(false);
    cachePool.clear();
    analyzing.clear();
    proxyJobs.clear();
    ++generation;
    pool.clear();
    for (auto it = posters.cbegin(); it != posters.cend(); ++it) timeline->setThumbnail(it.key(), {});
    posters.clear();
    tools->reset();
    projectPath = path;
    trackFile(path);
    if (!path.isEmpty()) tools->remember(path);
    history.clear();
    apply(next, next.clips.isEmpty() ? -1 : 0, 0);
    updateTitle();
    requestPosters();
    notice(path.isEmpty() ? "拖入素材开始剪辑    ·    Space 播放 / 暂停    ·    Ctrl+B 分割    ·    Ctrl+S 保存"
                          : "工程已打开    ·    " + QDir::toNativeSeparators(path));
}

void Editor::openFiles(const QStringList &paths) {
    if (paths.isEmpty()) return;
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
    for (const auto &c : std::as_const(next.clips))
        if (!c.lut.isEmpty() && !QFileInfo(c.lut).isFile()) missing<<c.lut;
    missing.removeDuplicates();
    resetProject(next, QFileInfo(path).absoluteFilePath());
    if (sharedProject) notice("此工程已在其他窗口打开或目录只读，保存时将另存副本。");
    if (!missing.isEmpty()) QMessageBox::warning(this, "素材离线",
        "可用「工程 → 重新关联素材」定位以下离线文件。\n" + missing.mid(0,8).join("\n"));
}

bool Editor::save(bool saveAs) {
    if (auto *focus = QApplication::focusWidget(); focus && properties->isAncestorOf(focus))
        focus->clearFocus();
    QString path = projectPath;
    if (sharedProject && !saveAs) {
        if (QMessageBox::question(this,"工程正在使用","当前工程已被其他窗口占用或目录只读。另存为新副本？")!=QMessageBox::Yes) return false;
        saveAs=true;
    }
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
    if (!writeProject(path)) return false;
    projectPath = path;
    history.setClean();
    tools->remember(path);
    tools->reset();
    updateTitle();
    notice("工程已保存    ·    " + QDir::toNativeSeparators(path));
    return true;
}

bool Editor::mayReplace() {
    if (auto *focus = QApplication::focusWidget(); focus && properties->isAncestorOf(focus))
        focus->clearFocus();
    if (exporting || importing) {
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
    if (project.clips.isEmpty() || importing || exporting) return;
    preview->pause();
    exporting=true;
    exportMovies(this,project,projectPath);
    exporting=false;
    updateActions();
}

void Editor::closeEvent(QCloseEvent *event) {
    if (hasActiveExport(this)) {
        event->ignore();
        QMessageBox::information(this,"正在后台导出","请等待导出完成，或先在导出队列中取消任务。");
        return;
    }
    if (mayReplace()) { tools->reset(); event->accept(); }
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
    if (e->matches(QKeySequence::Copy)) return copySelection(false);
    if (e->matches(QKeySequence::Cut)) return copySelection(true);
    if (e->matches(QKeySequence::Paste)) return paste();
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
            const auto frame=qRound64(preview->position()*project.fps/1000.);
            return seek(qRound64((frame+(e->key()==Qt::Key_Left?-1:1))*1000./project.fps));
        }
    }
    QMainWindow::keyPressEvent(e);
}
