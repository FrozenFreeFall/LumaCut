#include "Editor.h"
#include "Preview.h"
#include "MediaReader.h"
#include <QApplication>
#include <algorithm>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHeaderView>
#include <QInputDialog>
#include <QComboBox>
#include <QLockFile>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>

namespace {
QByteArray revision(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size()>64*1024*1024) return {};
    QCryptographicHash digest(QCryptographicHash::Sha256);
    return digest.addData(&file) ? digest.result() : QByteArray{};
}
std::unique_ptr<QLockFile> lease(const QString &file) {
    const QFileInfo info(file);
    QString path=info.canonicalFilePath();
    if (path.isEmpty()) path=info.absoluteFilePath();
    auto lock=std::make_unique<QLockFile>(path+".lock");
    lock->setStaleLockTime(0);
    return lock->tryLock(0) ? std::move(lock) : nullptr;
}
}
void Editor::trackFile(const QString &path) {
    writeLease.reset();
    sharedProject=false;
    fileRevision.clear();
    if (path.isEmpty()) return;
    writeLease=lease(path);
    fileRevision=revision(path);
    sharedProject=!writeLease || fileRevision.isEmpty();
}
bool Editor::writeProject(const QString &path) {
    const bool same=!projectPath.isEmpty() && QFileInfo(path)==QFileInfo(projectPath);
    std::unique_ptr<QLockFile> other;
    if (!same) other=lease(path);
    if ((same && (sharedProject || !writeLease)) || (!same && !other)) {
        QMessageBox::warning(this,"无法独占工程","工程正由其他窗口编辑，或当前目录不可写。请另存到其他路径。");
        return false;
    }
    if (same && revision(path)!=fileRevision) {
        QMessageBox::warning(this,"磁盘上的工程已变化","已停止写入，磁盘文件保持不变。请使用「另存为」保存当前版本。");
        sharedProject=true;
        updateTitle();
        return false;
    }
    if (QFileInfo(path).isSymLink() || std::any_of(project.library.cbegin(),project.library.cend(),[&](const Media &m){
        return QFileInfo(path)==QFileInfo(m.path);
    })) {
        QMessageBox::warning(this,"保存失败","不能覆盖原始素材或写入文件链接。请另选工程路径。");
        return false;
    }
    QString error;
    if (!project.save(path,error)) {
        QMessageBox::warning(this,"保存失败",error);
        return false;
    }
    if (!same) writeLease=std::move(other);
    fileRevision=revision(path);
    sharedProject=false;
    return true;
}

void Editor::manageTracks() {
    if (importing) return notice("请先等待导入完成");
    Project p=project;
    QDialog d(this);
    d.setWindowTitle("管理轨道");
    d.resize(620,510);
    auto *layout=new QVBoxLayout(&d);
    layout->addWidget(new QLabel("双击修改名称。勾选「跟随」的未锁定轨道会参与联动剪辑。"));
    auto *rows=new QTableWidget(0,4);
    rows->setHorizontalHeaderLabels({"类型","轨道名称","片段数","跟随"});
    rows->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Stretch);
    rows->setSelectionBehavior(QAbstractItemView::SelectRows);
    rows->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(rows);
    const QStringList labels{"视频","文字","音频"};
    auto populate=[&]{
        rows->setRowCount(0);
        QVector<int> counts(p.tracks.size(),0);
        for (const auto &c:std::as_const(p.clips)) ++counts[c.track];
        for (int i=0;i<p.tracks.size();++i) {
            rows->insertRow(i);
            const auto &track=p.tracks.at(i);
            const QStringList values{labels[p.trackKind(i)],track.name,QString::number(counts[i]),i?QString{}:QString("主轨")};
            for (int j=0;j<values.size();++j) {
                auto *item=new QTableWidgetItem(values[j]);
                auto flags=Qt::ItemIsEnabled | Qt::ItemIsSelectable;
                if (j==1) flags|=Qt::ItemIsEditable;
                if (j==3 && i) {
                    flags|=Qt::ItemIsUserCheckable;
                    item->setCheckState(track.ripple?Qt::Checked:Qt::Unchecked);
                }
                item->setFlags(flags);
                rows->setItem(i,j,item);
            }
        }
    };
    populate();
    auto sync=[&]{
        for (int i=0;i<rows->rowCount();++i) {
            auto text=rows->item(i,1)->text().trimmed();
            if (text.isEmpty() || text.size()>80) {
                rows->setCurrentCell(i,1);
                QMessageBox::warning(&d,"检查名称","请输入 1 至 80 个字符的轨道名。");return false;
            }
            p.tracks[i].name=text;
            if (i) p.tracks[i].ripple=rows->item(i,3)->checkState()==Qt::Checked;
        }
        return true;
    };
    auto *controls=new QHBoxLayout;
    for (int kind=0;kind<3;++kind) {
        auto *btn=new QPushButton("＋ "+labels[kind]);
        controls->addWidget(btn);
        connect(btn,&QPushButton::clicked,&d,[&,kind]{
            if (!sync()) return;
            const auto row=p.addTrack(kind,labels[kind]+QString::number(p.tracks.size()+1));
            if (row<0) return void(QMessageBox::warning(&d,"轨道数已达上限","每个工程最多 64 轨。"));
            populate();rows->setCurrentCell(row,1);rows->editItem(rows->item(row,1));
        });
    }
    auto *del=new QPushButton("删除自建空轨");
    controls->addWidget(del);layout->addLayout(controls);
    connect(del,&QPushButton::clicked,&d,[&]{
        if (!sync()) return;
        if (!p.removeTrack(rows->currentRow())) return void(QMessageBox::information(&d,"保留轨道","只能删除自建、已解锁且没有片段的轨道。"));
        populate();
    });
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&d,[&]{if(sync())d.accept();});
    connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    if (d.exec()) change(p,selected,preview->position(),"已更新轨道");
}

void Editor::reviewProject() {
    QStringList issues;
    QSet<QString> used,luts,fonts;
    qint64 size=0;
    for (const auto &c:std::as_const(project.clips)) {
        if (!c.isText()) used.insert(c.media.path);
        if (!c.lut.isEmpty()) luts.insert(c.lut);
        if (!c.caption.isEmpty() && !c.fx.value("adjustment").toBool()) fonts.insert(c.font);
        if (c.outMs<=c.inMs || (!c.isText() && !c.isImage() && !c.freeze && c.outMs>c.media.durationMs))
            issues<<"检查片段时长  "+c.media.path;
        if (c.media.hasAudio && c.fx.value("audioStream").toInt()>=qMax(c.media.audioStreams,1))
            issues<<"音流编号超出范围  "+c.media.path;
    }
    for (const auto &m:std::as_const(project.library)) {
        const QFileInfo f(m.path);
        if (!f.isFile() || !f.isReadable()) {
            issues<<(used.contains(m.path)?"素材离线  ":"未使用的离线素材  ")+m.path;

        } else if (used.contains(m.path)) size+=f.size();
    }
    for (auto path:luts) {
        if (!QFileInfo(path).isFile()) issues<<"缺少 LUT  "+path;
        else size+=QFileInfo(path).size();
    }
    for (const auto &font:fonts) if (!QFontDatabase::hasFamily(font)) issues<<"缺少字体  "+font;
    for (const auto &name:{"ffmpeg","ffprobe"}) if (toolPath(name).isEmpty()) issues<<"缺少程序  "+QString(name);
    QDialog d(this);d.resize(610,375);d.setWindowTitle("工程完整性检查");
    auto *col=new QVBoxLayout(&d);
    col->addWidget(new QLabel(QString("已用素材 %1 / %2    时间线打包约 %3 MB    发现 %4 项")
        .arg(used.size()).arg(project.library.size()).arg(size/1048576.,0,'f',1).arg(issues.size())));
    auto *result=new QPlainTextEdit;
    result->setReadOnly(true);
    result->setPlainText(issues.isEmpty()?"引用的文件和字体检查通过。":issues.join("\n"));
    col->addWidget(result);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    col->addWidget(buttons);d.exec();
}
