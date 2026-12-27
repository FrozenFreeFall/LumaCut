#include "Editor.h"
#include "Preview.h"
#include "EditOps.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QSettings>
#include <QRegularExpression>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

void Editor::updateUsage() {
    QSet<QString> next;
    for (const auto &c : std::as_const(project.clips)) if (!c.isText()) next.insert(c.media.path);
    const bool changed=next!=usedPaths;
    usedPaths=next;
    QHash<QString,int> rows;
    for (int i=0;i<project.library.size();++i) rows.insert(project.library.at(i).path,i);
    for (int i=0;i<library->count();++i) {
        auto *item=library->item(i);
        const auto path=item->data(Qt::UserRole).toString();
        const auto row=rows.value(path,-1);
        if (row<0) continue;
        const auto &m=project.library.at(row);
        const auto name=QFileInfo(path).fileName();
        const auto label=name+"\n"+(m.favorite?"★  ":"")+timeCode(m.durationMs).section('.',0,0)
            +(usedPaths.contains(path)?"  ·  已使用":"");
        if (item->text()!=label) item->setText(label);
        item->setToolTip(QStringList{m.folder,m.tags,path}.filter(QRegularExpression(".+")).join("\n"));
    }
    if (changed && category->currentIndex()>=6) filterLibrary();
}

void Editor::assetMenu(QMenu &menu) {
    menu.addAction("切换收藏",this,[this]{
        auto p=project;
        for (auto *item:library->selectedItems()) {
            const auto i=p.mediaIndex(item->data(Qt::UserRole).toString());
            if (i>=0) p.library[i].favorite=!p.library[i].favorite;
        }
        change(p,selected,preview->position(),"已更新收藏");
    });
    menu.addAction("加入公共素材库",this,[this]{
        QSettings s;
        auto paths=s.value("commonFiles").toStringList();
        for (auto *item:library->selectedItems()) {
            const auto path=item->data(Qt::UserRole).toString();
            if (!paths.contains(path,Qt::CaseInsensitive)) paths.append(path);
        }
        s.setValue("commonFiles",paths);
        notice("已记录公共素材路径，可在其他工程的「管理」中导入");
    });
    menu.addAction("文件夹、标签与公共库…",this,&Editor::manageAssets);
    menu.addSeparator();
}

void Editor::manageAssets() {
    if (importing) return notice("请等待素材导入完成");
    QDialog d(this);
    d.setWindowTitle("管理素材"); d.resize(800,525);
    auto *layout=new QVBoxLayout(&d);
    auto *tabs=new QTabWidget;
    layout->addWidget(tabs);
    auto *current=new QWidget;
    auto *col=new QVBoxLayout(current);
    tabs->addTab(current,"工程素材");
    col->addWidget(new QLabel("双击编辑文件夹和标签。用 / 分层，例如「旅行/乐东」。这些分类只保存在工程内。"));
    auto *table=new QTableWidget(int(project.library.size()),5);
    table->setHorizontalHeaderLabels({"素材","虚拟文件夹","标签","收藏","使用情况"});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Stretch);
    table->setColumnWidth(3,50);
    table->setColumnWidth(4,90);
    col->addWidget(table);
    const auto focus=library->currentItem()?library->currentItem()->data(Qt::UserRole).toString():QString{};
    for (int i=0;i<project.library.size();++i) {
        const auto &m=project.library.at(i);
        const QStringList cols{QFileInfo(m.path).fileName(),m.folder,m.tags,{},usedPaths.contains(m.path)?"已使用":"未使用"};
        for (int j=0;j<cols.size();++j) {
            auto *it=new QTableWidgetItem(cols[j]);
            if (j!=1 && j!=2) it->setFlags(it->flags() & ~Qt::ItemIsEditable);
            if (j==3) it->setCheckState(m.favorite?Qt::Checked:Qt::Unchecked);
            it->setToolTip(m.path);table->setItem(i,j,it);
        }
        if (focus==m.path) table->setCurrentCell(i,1);
    }
    auto *row=new QHBoxLayout;
    col->addLayout(row);
    for (int j:{1,2}) {
        auto *btn=new QPushButton(j==1?"移动选中项到文件夹":"设置选中项标签");
        row->addWidget(btn);
        connect(btn,&QPushButton::clicked,&d,[&,j]{
            const auto rows=table->selectionModel()->selectedRows();
            if (rows.isEmpty()) return;
            bool ok=false;
            const auto v=QInputDialog::getText(&d,table->horizontalHeaderItem(j)->text(),
                j==1?"输入路径，留空移到根目录":"输入标签，可用空格分隔",QLineEdit::Normal,{},&ok);
            if (ok) for (auto idx:rows) table->item(idx.row(),j)->setText(v.trimmed());
        });
    }
    auto *dups=new QPushButton("查找重复文件");
    row->addWidget(dups);
    connect(dups,&QPushButton::clicked,&d,[&]{
        QHash<qint64,int> counts;
        for (const auto &m:std::as_const(project.library)) ++counts[QFileInfo(m.path).size()];
        QProgressDialog progress("正在核对相同大小的文件…","取消",0,table->rowCount(),&d);
        progress.setWindowModality(Qt::WindowModal);
        QHash<QByteArray,int> seen;
        int matches=0,skipped=0;
        for (int i=0;i<table->rowCount();++i) {
            progress.setValue(i);
            if (progress.wasCanceled()) return;
            QFile f(project.library.at(i).path);
            if (!f.open(QIODevice::ReadOnly)) {++skipped;continue;}
            if (counts[f.size()]<2) continue;
            QCryptographicHash hash(QCryptographicHash::Sha256);
            while (!f.atEnd()) {
                const auto data=f.read(2*1024*1024);
                if (data.isEmpty()) break;
                hash.addData(data);
                QApplication::processEvents();
                if (progress.wasCanceled()) return;
            }
            if (f.error()!=QFile::NoError || f.pos()!=f.size()) {++skipped;continue;}
            const auto digest=hash.result();
            if (seen.contains(digest)) {
                table->item(i,4)->setText(QString("同第 %1 行").arg(seen[digest]+1));
                table->item(i,4)->setForeground(QColor("#ffbe73"));
                ++matches;
            } else seen.insert(digest,i);
        }
        progress.setValue(table->rowCount());
        QMessageBox::information(&d,"重复检查",QString("发现 %1 个内容相同的文件，跳过 %2 个无法读取的文件。保留所有原件。").arg(matches).arg(skipped));
    });
    auto *common=new QWidget;
    tabs->addTab(common,"公共素材库");
    auto *shared=new QVBoxLayout(common);
    shared->addWidget(new QLabel("公共库跨工程共享本地路径，移除条目不会删除文件。"));
    auto *paths=new QListWidget;
    paths->setSelectionMode(QAbstractItemView::ExtendedSelection);
    shared->addWidget(paths);
    auto list=QSettings().value("commonFiles").toStringList();
    paths->addItems(list);
    for (int i=0;i<list.size();++i) if (!QFileInfo(list[i]).isFile()) paths->item(i)->setForeground(QColor("#ff8c86"));
    auto *actions=new QHBoxLayout;
    shared->addLayout(actions);
    auto *plus=new QPushButton("添加文件…");
    auto *minus=new QPushButton("移出公共库");
    auto *import=new QPushButton("导入所选到当前工程");
    actions->addWidget(plus);actions->addWidget(minus);actions->addWidget(import);
    connect(plus,&QPushButton::clicked,&d,[&]{
        for (auto file:QFileDialog::getOpenFileNames(&d,"添加到公共库"))
            if (!list.contains(file,Qt::CaseInsensitive)) {list.append(file);paths->addItem(file);}
    });
    connect(minus,&QPushButton::clicked,&d,[&]{
        for (auto *item:paths->selectedItems()) {list.removeAll(item->text());delete item;}
    });
    QStringList toImport;
    connect(import,&QPushButton::clicked,&d,[&]{
        for (auto *item:paths->selectedItems()) toImport<<item->text();
        if (!toImport.isEmpty()) d.accept();
    });
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&d,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    if (!d.exec()) return;
    QSettings().setValue("commonFiles",list);
    auto p=project;
    bool changed=false;
    for (int i=0;i<table->rowCount();++i) {
        const auto &m=p.library.at(i);
        const auto folder=table->item(i,1)->text().trimmed();
        const auto tags=table->item(i,2)->text().trimmed();
        const bool fav=table->item(i,3)->checkState()==Qt::Checked;
        if (folder==m.folder && tags==m.tags && fav==m.favorite) continue;
        p.library[i].folder=folder;p.library[i].tags=tags;p.library[i].favorite=fav;changed=true;
    }
    if (changed) change(p,selected,preview->position(),"已整理素材");
    if (!toImport.isEmpty()) importFiles(toImport,-2);
}

void Editor::loadTemplate() {
    const auto path=QFileDialog::getOpenFileName(this,"由模板新建",{},"工程模板 (*.lctpl *.lcproj)");
    if (path.isEmpty()) return;
    Project p;
    QString error;
    if (!p.load(path,error)) return void(QMessageBox::warning(this,"读取模板失败",error));
    if (!mayReplace()) return;
    resetProject(defaults(),{});
    change(p,p.clips.isEmpty()?-1:0,0,"模板已载入，保存将创建新工程");
    requestPosters();
}

void Editor::savePreset(bool applyPreset) {
    const auto ids=selection();
    if (ids.isEmpty() || !editable(selected)) return notice("请选中可编辑的片段");
    const auto filter="LumaCut 效果预设 (*.lcfx)";
    if (!applyPreset) {
        const auto path=QFileDialog::getSaveFileName(this,"保存效果预设","片段效果.lcfx",filter);
        if (path.isEmpty()) return;
        auto c=project.clips.at(selected);
        if (c.fx.value("adjustment").toBool()) return notice("调整图层可随工程模板保存");
        // Use the project's checked codec without copying user media references or text.
        Project preset;
        c.groupId.clear();c.linkId.clear();c.compoundId.clear();
        c.fx.remove("glyphMs");c.fx.remove("audioStream");
        c.caption=c.isText()?QString("样式"):QString{};
        if (!c.isText()) {
            c.media.path=QFileInfo(path).absolutePath()+"/placeholder";
            c.media.tags.clear();c.media.folder.clear();
            preset.library.append(c.media);
        }
        c.track=c.isText()?3:c.isAudio()?5:0;
        preset.clips={c};
        QString error;
        if (!preset.save(path,error)) return void(QMessageBox::warning(this,"保存预设失败",error));
        return notice("已保存自定义预设，使用外部 LUT 时请保留该文件");
    }
    const auto path=QFileDialog::getOpenFileName(this,"应用预设到所选片段",{},filter);
    if (path.isEmpty()) return;
    QString error;
    Project preset;
    if (!preset.load(path,error) || preset.clips.size()!=1) return void(QMessageBox::warning(this,"预设无效",error));
    auto p=project;
    int count=0;
    for (int i:ids) {
        const auto &target=project.clips.at(i);
        auto c=preset.clips.first();
        if (!editable(i) || target.isAudio()!=c.isAudio() || target.isText()!=c.isText() ||
            c.fx.value("adjustment").toBool() || target.fx.value("adjustment").toBool()) continue;
        const double factor=double(target.duration())/c.duration();
        for (auto &key:c.keys) key.ms=qRound64(key.ms*factor);
        c.keys.erase(std::unique(c.keys.begin(),c.keys.end(),[](const auto &a,const auto &b){return a.ms==b.ms;}),c.keys.end());
        for (auto name:{"glyphMs","audioStream","shape"}) {
            c.fx.remove(name);
            if (target.fx.contains(name)) c.fx.insert(name,target.fx.value(name));
        }
        c.id=target.id;c.groupId=target.groupId;c.linkId=target.linkId;c.compoundId=target.compoundId;
        c.media=target.media;c.inMs=target.inMs;c.outMs=target.outMs;c.startMs=target.startMs;c.speed=target.speed;
        c.caption=target.caption;c.freeze=target.freeze;c.reverse=target.reverse;c.track=target.track;c.audioLane=target.audioLane;
        p.clips[i]=c;++count;
    }
    if (count) change(p,selected,preview->position(),QString("已应用预设到 %1 个片段").arg(count));
    else notice("预设类型与所选片段不匹配");
}
