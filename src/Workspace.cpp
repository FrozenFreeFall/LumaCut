#include "Editor.h"
#include "Style.h"
#include "Preview.h"
#include "Timeline.h"
#include "ProjectTools.h"
#include "Capture.h"
#include "SubtitleTools.h"
#include "AVTools.h"
#include "LiveBridge.h"
#include "PaperEdit.h"
void installVoiceTools(Editor *,QMenu *);
void installSeriesTools(Editor *,QMenu *);
#include "ProStudio.h"
void installInsights(Editor *,QMenu *);
void installGrading(Editor *,QMenu *);
#include <QLockFile>
#include <QSettings>
#include <QColorDialog>
#include <QInputDialog>
#include <QMimeData>
#include <QUrl>
#include <QMessageBox>
#include <QRegularExpression>

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSplitter>
#include <QVBoxLayout>

namespace {
class Bin : public QListWidget {
protected:
    QMimeData *mimeData(const QList<QListWidgetItem *> &items) const override {
        auto *mime=new QMimeData;
        QList<QUrl> urls;
        for (auto *item : items) urls<<QUrl::fromLocalFile(item->data(Qt::UserRole).toString());
        mime->setUrls(urls);
        return mime;
    }
};
QLabel *label(const QString &text, const char *style = "muted") {
    auto *l = new QLabel(text);
    l->setTextFormat(Qt::PlainText);
    l->setObjectName(style);
    return l;
}
QFrame *panel() {
    auto *p = new QFrame;
    p->setObjectName("panel");
    return p;
}
QPushButton *button(Symbol icon, const QString &title, const QString &tip,
                    const QString &style = "flat") {
    auto *b = new QPushButton(glyph(icon, style == "accent" || style == "play"
                                             ? QColor("#10241f") : QColor("#e4e7ef")), title);
    b->setToolTip(tip);
    b->setObjectName(style);
    b->setCursor(Qt::PointingHandCursor);
    b->setFocusPolicy(Qt::ClickFocus);
    b->setIconSize(QSize(17,17));
    return b;
}
QLabel *divider() {
    auto *l = label({}, "divider");
    l->setFixedSize(1,18);
    return l;
}
QDoubleSpinBox *number(const QString &suffix, double min, double max, int decimals, double step) {
    auto *box = new QDoubleSpinBox;
    box->setRange(min, max);
    box->setDecimals(decimals);
    box->setSingleStep(step);
    box->setSuffix(suffix);
    box->setKeyboardTracking(false);
    box->setMinimumWidth(112);
    return box;
}
}

Editor::Editor(QWidget *parent) : QMainWindow(parent) {
    resize(1380, 860);
    setMinimumSize(990, 640);
    setAcceptDrops(true);
    pool.setMaxThreadCount(2);
    history.setUndoLimit(100);
    cachePool.setMaxThreadCount(2);
    tools=new ProjectTools(this);
    connect(tools,&ProjectTools::openRequested,this,&Editor::openProject);
    connect(tools,&ProjectTools::recovered,this,[this](const Project &p){
        resetProject({},{});
        change(p,p.clips.isEmpty()?-1:0,0,"已恢复草稿，请另存工程");
        requestPosters();
    });
    connect(tools,&ProjectTools::relinked,this,[this](const Project &p){
        change(p,selected,preview->position(),"已重新关联素材");
        requestPosters();
    });

    auto *base = new QWidget;
    base->setObjectName("base");
    setCentralWidget(base);
    auto *layout = new QVBoxLayout(base);
    layout->setContentsMargins(7, 6, 7, 5);
    layout->setSpacing(6);
    layout->addWidget(makeHeader());
    auto *upper = new QSplitter;
    upper->setChildrenCollapsible(false);
    upper->setHandleWidth(6);
    upper->addWidget(makeLibrary());
    upper->addWidget(makeMonitor());
    upper->addWidget(makeInspector());
    upper->setSizes({286, 746, 308});
    upper->setStretchFactor(1, 1);
    auto *body = new QSplitter(Qt::Vertical);
    body->setHandleWidth(6);
    body->setChildrenCollapsible(false);
    body->addWidget(upper);
    body->addWidget(makeTimeline());
    body->setSizes({490, 266});
    body->setStretchFactor(0, 1);
    layout->addWidget(body, 1);
    message = label({});
    message->setMinimumWidth(1);
    message->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    message->setMargin(2);
    layout->addWidget(message);
    connect(&history, &QUndoStack::cleanChanged, this, &Editor::updateTitle);
    connect(preview, &Preview::errorOccurred, this, &Editor::notice);
    connect(preview, &Preview::positionChanged, this, &Editor::updatePosition);
    connect(preview, &Preview::playingChanged, this, [this](bool playing) {
        play->setIcon(glyph(playing ? Symbol::Pause : Symbol::Play, QColor("#112421")));
        play->setToolTip(playing ? "暂停  Space" : "播放  Space");
    });
    connect(preview,&Preview::importRequested,this,[this]{addFiles(true);});
    connect(&history,&QUndoStack::indexChanged,this,[this]{
        if (history.isClean()) tools->reset();
        else tools->dirty(project);
    });
    connect(preview,&Preview::cropRequested,this,[this](int edge,double amount){
        if (!editable(selected)) return;
        auto p=project;
        auto &c=p.clips[selected];
        double *sides[]={&c.cropLeft,&c.cropTop,&c.cropRight,&c.cropBottom};
        if (edge<0 || edge>=4 || c.isText() || c.isAudio()) return;
        auto &v=*sides[edge];
        const auto opposite=*sides[(edge+2)%4];
        v=qBound(0.,v+amount*(1-v-opposite),.979-opposite);
        change(p,selected,preview->position(),"已调整画面裁边");
    });
    connect(preview,&Preview::transformRequested,this,&Editor::updateClipTransform);
    resetProject(defaults(), {});
    restorePreferences();
}

QWidget *Editor::makeHeader() {
    auto *p = panel();
    p->setObjectName("top");
    auto *row = new QHBoxLayout(p);
    row->setContentsMargins(16, 9, 12, 9);
    row->setSpacing(10);
    auto *mark = label({});
    mark->setPixmap(glyph(Symbol::Logo).pixmap(30));
    row->addWidget(mark);
    row->addWidget(label("LumaCut", "brand"));
    row->addSpacing(10);
    row->addWidget(divider());
    auto *file = button(Symbol::Folder, "工程", "新建、打开或另存工程");
    auto *menu = new QMenu(file);
    auto command = [this, menu](QString text, QKeySequence key, auto fn) {
        auto *action = menu->addAction(text);
        action->setShortcut(key);
        connect(action, &QAction::triggered, this, fn);
        addAction(action);
    };
    command("新建工程", QKeySequence::New, [this] {
        if (mayReplace()) resetProject(defaults(), {});
    });
    command("打开工程…", QKeySequence::Open, [this] {
        const auto path = QFileDialog::getOpenFileName(this, "打开工程", {}, "LumaCut 工程 (*.lcproj)");
        if (!path.isEmpty()) openProject(path);
    });
    command("保存工程", QKeySequence::Save, [this] { save(); });
    command("另存为…", QKeySequence("Ctrl+Shift+S"), [this] { save(true); });
    menu->addSeparator();
    tools->addMenu(menu);
    menu->addAction("重新关联素材…",this,[this]{if (!importing) tools->relink(project); else notice("请等待导入结束");});
    menu->addAction("打包工程和素材…",this,[this]{if (!importing) tools->pack(project); else notice("请等待导入结束");});
    menu->addSeparator();
    command("导入素材到库…", QKeySequence("Ctrl+I"), [this] { addFiles(); });
    command("导出视频…", QKeySequence("Ctrl+E"), [this] { startExport(); });
    menu->addSeparator();
    menu->addAction("工程完整性检查…",this,&Editor::reviewProject);
    menu->addAction("仅打包时间线使用的素材…",this,[this]{ if (!importing) tools->pack(project,true); });
    file->setMenu(menu);
    row->addWidget(file);
    auto *text=button(Symbol::Plus,"文字","添加字幕、标题或标注");
    auto *titles=new QMenu(text);
    titles->addAction("添加字幕",this,[this]{addText();});
    titles->addAction("添加标题",this,[this]{addText(4);});
    titles->addAction("添加箭头或标注",this,[this]{addText(4,"➜");});
    titles->addSeparator();
    titles->addAction("导入字幕…",this,[this]{importSubtitles();});
    titles->addAction("自动识别字幕…",this,&Editor::recognize);
    titles->addAction("校对字幕与批量替换…",this,&Editor::proofread)->setObjectName("proofread");
    titles->addAction("合并双语 SRT…",this,&Editor::bilingual);
    titles->addAction("导出字幕…",this,&Editor::exportSubtitles);
    titles->addAction("图形与指示箭头…",this,&Editor::insertShape);
    installSubtitleTools(this,titles);
    text->setMenu(titles);
    row->addWidget(text);
    auto *rec=button(Symbol::Film,"录制","录音、录制桌面或窗口");
    row->addWidget(rec);
    connect(rec,&QPushButton::clicked,this,[this]{
        if (importing) return notice("请等待素材导入完成");
        preview->pause();
        const auto path=captureMedia(this);
        if (!path.isEmpty()) importFiles({path},path.endsWith(".wav",Qt::CaseInsensitive)?6:0,preview->position());
    });
    auto *edit=button(Symbol::Cut,"剪辑","片段、背景与封面");
    auto *actions=new QMenu(edit);
    installEditingMenu(actions);
    actions->addSeparator();
    actions->addAction("管理轨道…",this,&Editor::manageTracks);
    actions->addAction("横竖屏构图…",this,&Editor::fitVideo);
    actions->addAction("片段效果与关键帧…",this,[this]{inspectClip();});
    actions->addAction("音频分离到 A1",this,&Editor::separateAudio);
    actions->addAction("在播放头插入定格",this,&Editor::freezeFrame);
    actions->addAction("曲线变速…",this,&Editor::speedCurve);
    actions->addSeparator();
    actions->addAction("画布背景色…",this,[this]{
        auto color=QColorDialog::getColor(QColor(project.background),this,"画布背景");
        if (!color.isValid()) return;
        auto p=project; p.background=color.name();p.blurBackground=false;
        change(p,selected,preview->position(),"已设置画布背景");
    });
    actions->addAction("开启或关闭模糊背景",this,[this]{
        auto p=project;p.blurBackground=!p.blurBackground;
        change(p,selected,preview->position(),p.blurBackground?"已开启背景模糊":"已关闭背景模糊");
    });
    actions->addAction("制作封面…",this,&Editor::saveCover);
    actions->addAction("定位到时间…",QKeySequence("Ctrl+G"),this,[this]{
        bool ok=false;
        auto t=QInputDialog::getText(this,"跳转","时:分:秒.毫秒 或总秒数",QLineEdit::Normal,
            timeCode(preview->position()),&ok);
        if (!ok) return;
        const auto parts=t.trimmed().split(':');
        if (parts.size()>3) return notice("时间格式无效");
        double seconds=0;
        for (const auto &part : parts) {
            const double n=part.toDouble(&ok);
            if (!ok || !qIsFinite(n) || n<0 || n>1e10) return notice("时间格式无效");
            seconds=seconds*60+n;
        }
        seek(qRound64(seconds*1000));
    });
    addAction(actions->actions().last());
    edit->setMenu(actions);
    row->addWidget(edit);
    auto *mix=button(Symbol::Film,"音画","混音与画面处理");
    auto *mixMenu=new QMenu(mix);
    installAVTools(this,mixMenu);
    mix->setMenu(mixMenu);
    row->addWidget(mix);
    auto *ai=button(Symbol::Plus,"AI","文稿剪辑、批量制作和本地 AI 协作");
    auto *aiMenu=new QMenu(ai);
    installInsights(this,aiMenu);
    installPaperEdit(this,aiMenu);
    installVoiceTools(this,aiMenu);
    installSeriesTools(this,aiMenu);
    installLiveBridge(this,aiMenu);
    ai->setMenu(aiMenu);
    row->addWidget(ai);
    auto *studio=button(Symbol::Folder,"工具","素材、模板、缓存、设置与帮助");
    auto *studioMenu=new QMenu(studio);
    installStudioMenu(studioMenu);
    installProStudio(this,studioMenu);
    installGrading(this,studioMenu);
    studio->setMenu(studioMenu);
    row->addWidget(studio);
    name = label({}, "heading");
    name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    row->addWidget(name, 1);
    name->setAlignment(Qt::AlignCenter);
    auto *saveBtn = button(Symbol::Save, "保存", "保存工程  Ctrl+S");
    connect(saveBtn, &QPushButton::clicked, this, [this] { save(); });
    row->addWidget(saveBtn);
    render = button(Symbol::Export, "导出视频", "导出 MP4  Ctrl+E", "accent");
    connect(render, &QPushButton::clicked, this, &Editor::startExport);
    row->addWidget(render);
    return p;
}

QWidget *Editor::makeLibrary() {
    auto *p = panel();
    p->setMinimumWidth(220);
    auto *col = new QVBoxLayout(p);
    col->setContentsMargins(14,12,14,12);
    auto *row = new QHBoxLayout;
    row->addWidget(label("素材库", "heading"));
    count = label("0");
    row->addWidget(count);
    row->addStretch();
    auto *bins=new QPushButton("管理");
    bins->setToolTip("整理素材与公共素材库");
    row->addWidget(bins);
    connect(bins,&QPushButton::clicked,this,&Editor::manageAssets);
    importBtn = button(Symbol::Import, "导入", "导入素材到库  Ctrl+I", "accent");
    row->addWidget(importBtn);
    connect(importBtn,&QPushButton::clicked,this,[this]{addFiles();});
    col->addLayout(row);
    filter=new QLineEdit;
    filter->setPlaceholderText("搜索文件名、文件夹、标签…");
    filter->setClearButtonEnabled(true);
    col->addWidget(filter);
    auto *filters=new QHBoxLayout;
    category=new QComboBox;
    category->addItems({"全部","视频","图片","音频","动图","收藏","已使用","未使用"});
    sorting=new QComboBox;
    sorting->addItems({"导入顺序","按名称","按时长"});
    filters->addWidget(category,1);
    filters->addWidget(sorting,1);
    col->addLayout(filters);
    library = new Bin;
    library->setDragEnabled(true);
    library->setSelectionMode(QAbstractItemView::ExtendedSelection);
    library->setDragDropMode(QAbstractItemView::DragOnly);
    connect(filter,&QLineEdit::textChanged,this,&Editor::filterLibrary);
    connect(category,&QComboBox::currentIndexChanged,this,&Editor::filterLibrary);
    connect(sorting,&QComboBox::currentIndexChanged,this,&Editor::filterLibrary);
    library->setIconSize({88,50});
    library->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    library->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    library->setUniformItemSizes(true);
    library->setSpacing(2);
    library->setAcceptDrops(false);
    col->addWidget(library, 1);
    auto *empty = label("拖入本地视频\n或点击上方「导入」");
    empty->setAlignment(Qt::AlignCenter);
    auto *hint = new QVBoxLayout(library);
    hint->addWidget(empty);
    empty->setAttribute(Qt::WA_TransparentForMouseEvents);
    connect(library->model(), &QAbstractItemModel::rowsInserted, empty, &QLabel::hide);
    connect(library->model(), &QAbstractItemModel::modelReset, empty, &QLabel::show);
    add = button(Symbol::Plus, "添加到时间线", "双击素材也可追加到末尾", "secondary");
    col->addWidget(add);
    connect(add, &QPushButton::clicked, this, [this]{ append(library->currentRow()); });
    connect(library, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem *item){ append(library->row(item)); });
    connect(library, &QListWidget::currentRowChanged, this, [this](int i){ add->setEnabled(i >= 0); });
    auto *bottom=new QHBoxLayout;
    for (auto pair : {qMakePair(QString("文件夹"),0),qMakePair(QString("预览"),1),qMakePair(QString("移除"),2)}) {
        auto *b=new QPushButton(pair.first);
        bottom->addWidget(b);
        connect(b,&QPushButton::clicked,this,[this,id=pair.second]{editLibrary(id);});
    }
    col->addLayout(bottom);
    library->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(library,&QListWidget::customContextMenuRequested,this,[this](QPoint pos){
        auto *item=library->itemAt(pos);
        if (!item) return;
        int row=library->row(item);
        QMenu m;
        m.addAction("预览原始素材",this,[this]{editLibrary(1);});
        assetMenu(m);
        for (int track=0;track<project.tracks.size();++track) if (project.trackKind(track)!=1)
            m.addAction("在播放头添加到 "+project.tracks[track].name,this,[this,row,track]{
                insertMedia(row,track,preview->position());
            });
        m.exec(library->viewport()->mapToGlobal(pos));
    });
    return p;
}

QWidget *Editor::makeMonitor() {
    auto *p = panel();
    auto *col = new QVBoxLayout(p);
    col->setContentsMargins(12, 12, 12, 10);
    col->setSpacing(9);
    auto *row = new QHBoxLayout;
    row->addWidget(label("预览", "heading"));
    row->addStretch();
    quality=new QComboBox;
    quality->addItem("原画",1);
    for (int d : {2,4,8}) quality->addItem(QString("1/%1").arg(d),d);
    quality->setToolTip("预览清晰度，降低分辨率时自动生成代理，导出始终使用原文件");
    row->addWidget(quality);
    connect(quality,&QComboBox::activated,this,[this]{newProxy(quality->currentData().toInt());});
    canvas = new QComboBox;
    canvas->setToolTip("工程画布 · 等比适配");
    for (const QSize size : {QSize(1280,720), QSize(1920,1080), QSize(3840,2160),
                             QSize(720,1280), QSize(1080,1920), QSize(2160,3840), QSize(1080,1080)}) {
        canvas->addItem(QString("%1 × %2").arg(size.width()).arg(size.height()), size);
    }
    row->addWidget(canvas);
    fps = new QComboBox;
    for (const int n : {24,25,30,50,60}) fps->addItem(QString("%1 fps").arg(n), n);
    fps->setToolTip("导出帧率");
    row->addWidget(fps);
    connect(canvas, &QComboBox::activated, this, &Editor::applySettings);
    connect(fps, &QComboBox::activated, this, &Editor::applySettings);
    col->addLayout(row);
    preview = new Preview;
    col->addWidget(preview, 1);
    auto *bar = new QHBoxLayout;
    currentTime = label({}, "now");
    totalTime = label({}, "total");
    bar->addWidget(currentTime);
    bar->addWidget(totalTime);
    bar->addStretch();
    auto *prev = button(Symbol::Previous, {}, "上一个切点  Home 回到开头");
    auto *next = button(Symbol::Next, {}, "下一个切点  End 跳到结尾");
    play = button(Symbol::Play, {}, "播放  Space", "play");
    play->setFixedSize(34,34);
    bar->addWidget(prev);
    bar->addWidget(play);
    bar->addWidget(next);
    connect(play, &QPushButton::clicked, preview, &Preview::togglePlayback);
    connect(prev, &QPushButton::clicked, this, [this] {
        seek(project.startOf(project.indexAt(preview->position()-1)));
    });
    connect(next, &QPushButton::clicked, this, [this] {
        seek(project.startOf(project.indexAt(preview->position())+1));
    });
    col->addLayout(bar);
    return p;
}

QWidget *Editor::makeInspector() {
    auto *p = panel();
    p->setMinimumWidth(244);
    auto *col = new QVBoxLayout(p);
    col->setContentsMargins(16,16,14,12);
    col->addWidget(label("片段属性", "heading"));
    noSelection = label("选择时间线上的片段\n调整画面时长、音量与字幕");
    noSelection->setAlignment(Qt::AlignCenter);
    col->addWidget(noSelection, 1);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    properties = scroll;
    auto *page = new QWidget;
    page->setObjectName("inspector");
    page->setStyleSheet("QWidget#inspector { background: #1a1d24; }");
    scroll->setWidget(page);
    auto *fields = new QVBoxLayout(page);
    fields->setContentsMargins(0, 8, 4, 0);
    fields->setSpacing(12);
    clipName = label({}, "heading");
    clipName->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    fields->addWidget(clipName);
    clipInfo = label({});
    fields->addWidget(clipInfo);
    for (auto pair : {qMakePair(QString("画面 · 关键帧"),0),qMakePair(QString("调色 · 特效 · 转场"),1),
                      qMakePair(QString("文字样式"),2),qMakePair(QString("声音 · 混音"),3)}) {
        auto *b=new QPushButton(pair.first);
        fields->addWidget(b);
        connect(b,&QPushButton::clicked,this,[this,id=pair.second]{inspectClip(id);});
    }
    auto *form = new QFormLayout;
    form->setVerticalSpacing(10);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    offsetBox=number(" 秒",0,315360000,3,.1);
    form->addRow(label("轨道起点"),offsetBox);
    start = number(" 秒", 0, 604800, 3, 0.1);
    end = number(" 秒", 0, 604800, 3, 0.1);
    speed = number(" ×", 0.25, 4.0, 2, 0.25);
    volume = number(" %", 0, 400, 0, 5);
    form->addRow(label("原片入点"), start);
    form->addRow(label("原片出点"), end);
    form->addRow(label("播放速度"), speed);
    form->addRow(label("原声音量"), volume);
    for (auto *box : {offsetBox,start,end,speed,volume})
        connect(box, &QDoubleSpinBox::editingFinished, this, &Editor::applyProperties);
    fields->addLayout(form);
    fields->addWidget(label("片段字幕"));
    caption = new QLineEdit;
    caption->setPlaceholderText("输入文字，按回车确认");
    caption->setMaxLength(100);
    connect(caption, &QLineEdit::editingFinished, this, &Editor::applyProperties);
    fields->addWidget(caption);
    auto *reset = new QPushButton("重置速度、音量和字幕");
    connect(reset, &QPushButton::clicked, this, [this] {
        speed->setValue(1); volume->setValue(100); caption->clear(); applyProperties();
    });
    fields->addWidget(reset);
    fields->addStretch();
    col->addWidget(scroll, 1);
    return p;
}

QWidget *Editor::makeTimeline() {
    auto *p = panel();
    auto *col = new QVBoxLayout(p);
    col->setContentsMargins(0, 6, 0, 0);
    auto *row = new QHBoxLayout;
    row->setContentsMargins(10,0,10,0);
    row->setSpacing(4);
    auto *undo = button(Symbol::Undo, {}, "撤销  Ctrl+Z");
    auto *redo = button(Symbol::Redo, {}, "重做  Ctrl+Y");
    undo->setEnabled(false);
    redo->setEnabled(false);
    connect(undo, &QPushButton::clicked, &history, &QUndoStack::undo);
    connect(redo, &QPushButton::clicked, &history, &QUndoStack::redo);
    connect(&history, &QUndoStack::canUndoChanged, undo, &QPushButton::setEnabled);
    connect(&history, &QUndoStack::canRedoChanged, redo, &QPushButton::setEnabled);
    row->addWidget(undo);
    row->addWidget(redo);
    row->addWidget(divider());
    split = button(Symbol::Cut, "分割", "按播放头分割  Ctrl+B");
    copy = button(Symbol::Copy, "复制", "在所选片段之后插入副本  Ctrl+D");
    remove = button(Symbol::Delete, "删除", "移除所选片段并自动合拢  Delete");
    connect(split, &QPushButton::clicked, this, &Editor::splitAtCursor);
    connect(copy, &QPushButton::clicked, this, &Editor::duplicate);
    connect(remove, &QPushButton::clicked, this, &Editor::removeClip);
    row->addWidget(split);
    row->addWidget(copy);
    row->addWidget(remove);
    auto *snap=new QPushButton("吸附");
    snap->setCheckable(true); snap->setChecked(true);
    row->addWidget(snap);
    auto *help=label("M 标记   I / O 区间   L 循环");
    help->setMinimumWidth(0);
    help->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    row->addWidget(help,1);
    timeline = new Timeline;
    connect(snap,&QPushButton::toggled,timeline,&Timeline::setSnapping);
    auto *fit = button(Symbol::Fit, "适应", "缩放至可见范围");
    auto *out = button(Symbol::Minus, {}, "缩小");
    auto *in = button(Symbol::Plus, {}, "放大");
    auto *slider = new QSlider(Qt::Horizontal);
    slider->setRange(1,500);
    slider->setValue(100);
    slider->setFixedWidth(124);
    slider->setToolTip("按住 Ctrl 滚动鼠标缩放");
    connect(out, &QPushButton::clicked, slider, [slider]{ slider->setValue(slider->value()-20); });
    connect(in, &QPushButton::clicked, slider, [slider]{ slider->setValue(slider->value()+20); });
    connect(fit, &QPushButton::clicked, timeline, &Timeline::fit);
    connect(slider, &QSlider::valueChanged, timeline, &Timeline::setZoom);
    connect(timeline,&Timeline::zoomChanged,slider,[slider](int v){const QSignalBlocker block(slider);slider->setValue(v);});
    row->addWidget(fit);
    row->addWidget(out);
    row->addWidget(slider);
    row->addWidget(in);
    col->addLayout(row);
    col->addWidget(timeline, 1);
    connect(timeline, &Timeline::selectionRequested, this, &Editor::select);
    connect(timeline, &Timeline::seekRequested, this, &Editor::seek);
    connect(timeline, &Timeline::moveRequested, this, &Editor::moveClip);
    connect(timeline, &Timeline::trimRequested, this, &Editor::trimClip);
    connect(timeline,&Timeline::filesDroppedAt,this,&Editor::importFiles);
    connect(timeline,&Timeline::cursorRequested,preview,&Preview::seek);
    connect(timeline,&Timeline::editRequested,this,&Editor::change);
    return p;
}
