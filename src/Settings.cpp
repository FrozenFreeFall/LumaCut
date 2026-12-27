#include "Editor.h"
#include "Preview.h"
#include "MediaReader.h"
#include "ExportDialog.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {
void enforceQuota(QThreadPool *pool) {
    const qint64 mb=qBound(256,QSettings().value("cacheMB",8192).toInt(),262144);
    (void)QtConcurrent::run(pool,[mb]{maintainMediaCache(mb*1048576);});
}
QString hotkeyId(const QAction *a) {return "shortcuts/"+a->text();}
}

Project Editor::defaults() const {
    QSettings s;
    Project p;
    auto canvasSize=s.value("canvas",QSize(1920,1080)).toSize();
    if (canvasSize.isValid() && canvasSize.width()>=64 && canvasSize.height()>=64 &&
        canvasSize.width()<=4096 && canvasSize.height()<=4096 &&
        !(canvasSize.width()%2) && !(canvasSize.height()%2)) {
        p.width=canvasSize.width();p.height=canvasSize.height();
    }
    p.fps=qBound(1,s.value("fps",30).toInt(),60);
    p.ripple=s.value("rippleDefault",false).toBool();
    return p;
}
void Editor::restorePreferences() {
    QSettings s;
    for (auto *action:actions()) {
        if (action->shortcut().isEmpty()) continue;
        action->setProperty("originalShortcut",action->shortcut().toString(QKeySequence::PortableText));
        const auto shortcut=s.value(hotkeyId(action)).toString();
        if (!shortcut.isEmpty()) action->setShortcut(QKeySequence::fromString(shortcut,QKeySequence::PortableText));
    }
    int i=quality->findData(s.value("previewDivisor",1).toInt());
    quality->setCurrentIndex(qMax(0,i));
    if (!QStandardPaths::isTestModeEnabled()) enforceQuota(&cachePool);
}

void Editor::preferences() {
    QSettings s;
    QDialog d(this);
    d.setWindowTitle("偏好设置");d.resize(565,500);
    auto *col=new QVBoxLayout(&d);
    auto *tabs=new QTabWidget;
    col->addWidget(tabs);
    auto *general=new QWidget;
    tabs->addTab(general,"工程与播放");
    auto *form=new QFormLayout(general);
    auto *dims=new QComboBox;
    for (int i=0;i<canvas->count();++i) dims->addItem(canvas->itemText(i),canvas->itemData(i));
    const auto def=defaults();
    dims->setCurrentIndex(qMax(0,dims->findData(QSize(def.width,def.height))));
    auto *rate=new QComboBox;
    for (int i=0;i<fps->count();++i) rate->addItem(fps->itemText(i),fps->itemData(i));
    rate->setCurrentIndex(qMax(0,rate->findData(def.fps)));
    auto *ripple=new QCheckBox("新工程开启跨轨联动");
    ripple->setChecked(def.ripple);
    auto *proxy=new QComboBox;
    for (int i=0;i<quality->count();++i) proxy->addItem(quality->itemText(i),quality->itemData(i));
    proxy->setCurrentIndex(quality->currentIndex());
    auto *delay=new QSpinBox;delay->setRange(2,300);delay->setSuffix(" 秒");delay->setValue(s.value("draftSeconds",5).toInt());
    auto *encoder=new QComboBox;
    encoder->addItem("CPU · x264","libx264");
    encoder->addItem("NVIDIA · NVENC","h264_nvenc");encoder->addItem("Intel · QSV","h264_qsv");
    encoder->addItem("AMD · AMF","h264_amf");
    encoder->setCurrentIndex(qMax(0,encoder->findData(s.value("previewEncoder","libx264"))));
    auto *gpu=new QCheckBox("使用 OpenGL 加速画布显示（重启生效）");
    gpu->setChecked(s.value("gpuViewport",false).toBool());
    auto *preload=new QCheckBox("空闲时预渲染下一个 5 秒窗口");
    preload->setChecked(s.value("preload",true).toBool());
    form->addRow("新建工程画布",dims);form->addRow("默认帧率",rate);form->addRow("",ripple);
    form->addRow("自动草稿间隔",delay);form->addRow("预览清晰度",proxy);form->addRow("多轨预览编码",encoder);
    form->addRow("",new QLabel("硬件编码不可用时自动切回 CPU。"));
    form->addRow("",gpu);
    form->addRow("",preload);
    auto *keys=new QTableWidget(0,2);
    tabs->addTab(keys,"菜单快捷键");
    keys->setHorizontalHeaderLabels({"命令","按下新按键组合"});
    keys->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    QVector<QAction*> commands;
    for (auto *a:actions()) {
        if (!a->property("originalShortcut").isValid()) continue;
        const int row=keys->rowCount();
        keys->insertRow(row);
        auto *item=new QTableWidgetItem(a->text());item->setFlags(Qt::ItemIsEnabled);keys->setItem(row,0,item);
        auto *edit=new QKeySequenceEdit(a->shortcut());
        edit->setMaximumSequenceLength(1);
        edit->setToolTip("清空以恢复默认值 "+a->property("originalShortcut").toString());
        keys->setCellWidget(row,1,edit);keys->setRowHeight(row,37);commands.append(a);
    }
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    col->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    connect(buttons,&QDialogButtonBox::accepted,&d,[&]{
        QSet<QString> used{"Ctrl+Z","Ctrl+Y","Ctrl+X","Ctrl+V","Ctrl+C","Ctrl+A","Ctrl+B","Ctrl+D","Ctrl+Left","Ctrl+Right"};
        QVector<QKeySequence> seq;
        for (int i=0;i<commands.size();++i) {
            auto key=static_cast<QKeySequenceEdit*>(keys->cellWidget(i,1))->keySequence();
            if (key.isEmpty()) key=QKeySequence::fromString(commands[i]->property("originalShortcut").toString(),QKeySequence::PortableText);
            const auto text=key.toString(QKeySequence::PortableText);
            if (used.contains(text) || key.isEmpty() || !(key[0].keyboardModifiers() & (Qt::ControlModifier|Qt::AltModifier))) {
                tabs->setCurrentWidget(keys);keys->setCurrentCell(i,1);
                return void(QMessageBox::warning(&d,"快捷键冲突","请使用未占用的 Ctrl 或 Alt 组合键。"));
            }
            used.insert(text);seq.append(key);
        }
        for (int i=0;i<seq.size();++i) {
            commands[i]->setShortcut(seq[i]);
            s.setValue(hotkeyId(commands[i]),seq[i].toString(QKeySequence::PortableText));
        }
        d.accept();
    });
    if (!d.exec()) return;
    s.setValue("canvas",dims->currentData());s.setValue("fps",rate->currentData());
    s.setValue("draftSeconds",delay->value());s.setValue("rippleDefault",ripple->isChecked());
    s.setValue("previewDivisor",proxy->currentData());s.setValue("previewEncoder",encoder->currentData());
    s.setValue("gpuViewport",gpu->isChecked());
    s.setValue("preload",preload->isChecked());
    quality->setCurrentIndex(proxy->currentIndex());newProxy(proxy->currentData().toInt());
}

void Editor::manageCache() {
    QSettings s;
    QDialog d(this);d.setWindowTitle("缓存与代理");d.resize(580,380);
    auto *layout=new QVBoxLayout(&d);
    auto *stats=new QLabel;layout->addWidget(stats);
    auto *folder=new QLabel(QDir::toNativeSeparators(mediaCacheRoot()));
    folder->setWordWrap(true);folder->setTextInteractionFlags(Qt::TextSelectableByMouse);layout->addWidget(folder);
    auto *pick=new QPushButton("更改缓存目录…");
    if (!qEnvironmentVariableIsEmpty("LUMACUT_CACHE_DIR")) {
        pick->setText("目录由 LUMACUT_CACHE_DIR 指定");pick->setEnabled(false);
    }
    layout->addWidget(pick);
    auto *limit=new QSpinBox;limit->setRange(256,262144);limit->setSuffix(" MB");limit->setValue(s.value("cacheMB",8192).toInt());
    auto *form=new QFormLayout;layout->addLayout(form);form->addRow("启动时按最早写入顺序清理至",limit);
    auto *qualityBox=new QComboBox;
    for (int n:{2,4,8}) qualityBox->addItem(QString("1/%1").arg(n),n);
    form->addRow("代理规格",qualityBox);
    auto *row=new QHBoxLayout;layout->addLayout(row);
    auto refresh=[&]{
        const auto info=maintainMediaCache();
        stats->setText(QString("%1 个缓存文件，包含 %2 个视频代理，共 %3 MB").arg(info.files).arg(info.proxies).arg(info.size/1048576.,0,'f',1));
    };
    refresh();
    connect(pick,&QPushButton::clicked,&d,[&]{
        auto path=QFileDialog::getExistingDirectory(&d,"选择缓存目录");
        if (path.isEmpty()) return;
        if (!QFileInfo(path).isWritable()) return void(QMessageBox::warning(&d,"路径不可用","请选择可写目录。"));
        s.setValue("cacheRoot",path);s.sync();folder->setText(QDir::toNativeSeparators(path));refresh();
    });
    auto *make=new QPushButton("生成代理");
    auto *reset=new QPushButton("清除代理");
    auto *all=new QPushButton("清除全部缓存");
    row->addWidget(make);row->addWidget(reset);row->addWidget(all);
    connect(make,&QPushButton::clicked,&d,[&]{
        quality->setCurrentIndex(quality->findData(qualityBox->currentData()));newProxy(qualityBox->currentData().toInt());d.accept();
    });
    auto purge=[&](bool onlyProxies){
        if (cachePool.activeThreadCount() || importing || !proxyJobs.isEmpty()) return void(QMessageBox::information(&d,"正在写入","请等待当前分析、导入或代理任务完成。"));
        if (QMessageBox::question(&d,"确认清理","仅移除当前目录内由 LumaCut 生成的缓存，原片保留。继续？")!=QMessageBox::Yes) return;
        quality->setCurrentIndex(0);newProxy(1);
        const auto result=maintainMediaCache(0,onlyProxies);
        if (!onlyProxies) preview->clearSegments();
        refresh();
        QMessageBox::information(&d,"清理完成",QString("移除 %1 个文件，%2 个文件被占用或不可写。").arg(result.removed).arg(result.failed));
    };
    connect(reset,&QPushButton::clicked,&d,[&]{purge(true);});connect(all,&QPushButton::clicked,&d,[&]{purge(false);});
    auto *done=new QPushButton("完成");layout->addWidget(done);
    connect(done,&QPushButton::clicked,&d,&QDialog::accept);
    d.exec();
    s.setValue("cacheMB",limit->value());
    if (quality->currentIndex()==0) enforceQuota(&cachePool);
}
void Editor::taskCenter() {
    auto *d=new QDialog(this);d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle("后台任务");d->resize(450,335);
    auto *layout=new QVBoxLayout(d);
    auto *text=new QLabel;text->setWordWrap(true);layout->addWidget(text);
    auto *jobs=new QListWidget;layout->addWidget(jobs);
    auto *reopen=new QPushButton("查看后台导出队列");
    layout->addWidget(reopen);
    connect(reopen,&QPushButton::clicked,d,[this]{
        for (auto *dialog:findChildren<QDialog*>()) if (dialog->property("activeExport").toBool()) {
            dialog->showNormal();dialog->raise();dialog->activateWindow();return;
        }
        notice("当前没有正在运行的导出队列");
    });
    auto *cancel=new QPushButton("取消分析和代理生成");
    layout->addWidget(cancel);
    auto refresh=[this,text,jobs,cancel]{
        text->setText(QString("素材导入 %1    分析 %2    代理 %3\n预览合成 %4    缓存窗口 %5    导出 %6")
            .arg(importing?"进行中":"空闲").arg(analyzing.size()).arg(proxyJobs.size())
            .arg(preview->isRendering()?"进行中":"空闲").arg(preview->cachedSegments()).arg(hasActiveExport(this)?"进行中":"空闲"));
        jobs->clear();
        for (const auto &path:std::as_const(analyzing)) jobs->addItem("分析  "+QFileInfo(path).fileName());
        for (const auto &path:std::as_const(proxyJobs)) jobs->addItem("代理  1/"+path.left(1)+"  "+QFileInfo(path.mid(1)).fileName());
        cancel->setEnabled(!proxyJobs.isEmpty() || !analyzing.isEmpty());
    };
    connect(cancel,&QPushButton::clicked,d,[this,refresh]{
        stopped->store(true);
        stopped=std::make_shared<std::atomic_bool>(false);
        cachePool.clear();analyzing.clear();proxyJobs.clear();
        ++generation;refresh();
    });
    auto *timer=new QTimer(d);
    connect(timer,&QTimer::timeout,d,refresh);
    timer->start(600);refresh();d->show();
}
