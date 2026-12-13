#include "Editor.h"
#include "Style.h"
#include "Preview.h"
#include "Timeline.h"
#include "Exporter.h"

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
    exporter = new Exporter(this);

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
    connect(preview, &Preview::importRequested, this, &Editor::addFiles);
    resetProject({}, {});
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
        if (mayReplace()) resetProject({}, {});
    });
    command("打开工程…", QKeySequence::Open, [this] {
        const auto path = QFileDialog::getOpenFileName(this, "打开工程", {}, "LumaCut 工程 (*.lcproj)");
        if (!path.isEmpty()) openProject(path);
    });
    command("保存工程", QKeySequence::Save, [this] { save(); });
    command("另存为…", QKeySequence("Ctrl+Shift+S"), [this] { save(true); });
    menu->addSeparator();
    command("导入视频…", QKeySequence("Ctrl+I"), [this] { addFiles(); });
    command("导出视频…", QKeySequence("Ctrl+E"), [this] { startExport(); });
    file->setMenu(menu);
    row->addWidget(file);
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
    importBtn = button(Symbol::Import, "导入", "导入视频并追加至时间线  Ctrl+I", "accent");
    row->addWidget(importBtn);
    connect(importBtn, &QPushButton::clicked, this, &Editor::addFiles);
    col->addLayout(row);
    library = new QListWidget;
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
    auto *form = new QFormLayout;
    form->setVerticalSpacing(10);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    start = number(" 秒", 0, 604800, 3, 0.1);
    end = number(" 秒", 0, 604800, 3, 0.1);
    speed = number(" ×", 0.25, 4.0, 2, 0.25);
    volume = number(" %", 0, 100, 0, 5);
    form->addRow(label("原片入点"), start);
    form->addRow(label("原片出点"), end);
    form->addRow(label("播放速度"), speed);
    form->addRow(label("原声音量"), volume);
    for (auto *box : {start,end,speed,volume})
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
    row->addStretch();
    timeline = new Timeline;
    auto *fit = button(Symbol::Fit, "适应", "缩放至可见范围");
    auto *out = button(Symbol::Minus, {}, "缩小");
    auto *in = button(Symbol::Plus, {}, "放大");
    auto *slider = new QSlider(Qt::Horizontal);
    slider->setRange(10,500);
    slider->setValue(100);
    slider->setFixedWidth(124);
    slider->setToolTip("按住 Ctrl 滚动鼠标缩放");
    connect(out, &QPushButton::clicked, slider, [slider]{ slider->setValue(slider->value()-20); });
    connect(in, &QPushButton::clicked, slider, [slider]{ slider->setValue(slider->value()+20); });
    connect(fit, &QPushButton::clicked, timeline, &Timeline::fit);
    connect(slider, &QSlider::valueChanged, timeline, &Timeline::setZoom);
    connect(timeline, &Timeline::zoomChanged, slider, &QSlider::setValue);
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
    connect(timeline, &Timeline::filesDropped, this, &Editor::importFiles);
    return p;
}
