#include "ExportDialog.h"
#include "Exporter.h"
#include "MediaReader.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSaveFile>
#include <QSettings>
#include <QInputDialog>
#include <QMenu>
#include <QApplication>
#include <algorithm>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <memory>
#include <utility>

ExportOptions batchOptions(const Project &project,ExportOptions options,bool inheritVideoSettings) {
    if(inheritVideoSettings) {
        options.width=project.width; options.height=project.height; options.fps=project.fps;
    }
    options.startMs=0; options.endMs=project.duration();
    return options;
}

namespace {
struct Job {
    Project project;
    ExportOptions options;
    QString target, detail;
    enum State { Waiting, Active, Done, Failed, Cancelled } state = Waiting;
};

QJsonObject encodeOptions(const ExportOptions &o) {
    return {{"encoder",o.encoder},{"width",o.width},{"height",o.height},{"fps",o.fps},{"quality",o.crf},
            {"videoRate",o.videoKbps},{"audioRate",o.audioKbps},{"preset",o.preset},{"fallback",o.fallback},{"hardwareDecode",o.hardwareDecode},
            {"alpha",o.alpha},{"sequence",o.sequence},{"subtitles",int(o.subtitles)},{"inspect",o.inspect},
            {"start",o.startMs},{"end",o.endMs},{"title",o.title},{"artist",o.author},{"cover",o.cover}};
}

ExportOptions decodeOptions(const QJsonObject &s) {
    ExportOptions o;
    o.encoder=s["encoder"].toString(); o.width=s["width"].toInt(); o.height=s["height"].toInt();
    o.fps=s["fps"].toDouble(); o.crf=s["quality"].toInt(); o.videoKbps=s["videoRate"].toInt();
    o.audioKbps=s["audioRate"].toInt(); o.preset=s["preset"].toString();
    if(!QStringList{"ultrafast","veryfast","medium","slow"}.contains(o.preset)) o.preset="veryfast";
    o.hardwareDecode=s["hardwareDecode"].toBool(); o.fallback=s["fallback"].toBool(); o.alpha=s["alpha"].toBool(); o.sequence=s["sequence"].toBool();
    o.subtitles=ExportOptions::SubtitleMode(qBound(0,s["subtitles"].toInt(),3));
    o.inspect=s["inspect"].toBool(); o.startMs=s["start"].toInteger(); o.endMs=s["end"].toInteger();
    o.title=s["title"].toString(); o.author=s["artist"].toString(); o.cover=s["cover"].toString();
    return o;
}

QSpinBox *number(int low, int high, int value, int step = 1) {
    auto *box = new QSpinBox;
    box->setRange(low, high);
    box->setSingleStep(step);
    box->setValue(value);
    box->setKeyboardTracking(false);
    return box;
}

QString displayEncoder(const QString &name) {
    if (name == "libx264") return "H.264 · CPU x264";
    if (name == "libx265") return "H.265 · CPU x265";
    if (name == "libaom-av1") return "AV1 · CPU AOM";
    if (name == "libsvtav1") return "AV1 · CPU SVT";
    if (name == "libvpx-vp9") return "VP9 · CPU";
    const QString type = name.startsWith("h264") ? "H.264" : name.startsWith("hevc") ? "H.265" : "AV1";
    const QString gpu = name.endsWith("_nvenc") ? "NVIDIA NVENC" :
                        name.endsWith("_qsv") ? "Intel QSV" : "AMD AMF";
    return type + " · " + gpu;
}

class ExportDialog final : public QDialog {
public:
    ExportDialog(QWidget *parent, const Project &project, const QString &projectPath, QString tool)
        : QDialog(parent), source(project), ffmpeg(std::move(tool)) {
        setWindowTitle("导出与任务队列");
        setObjectName("LumaCutExport");
        backgroundAllowed=parent!=nullptr;
        resize(900, 590);
        setMinimumSize(700, 460);
        setStyleSheet("QSpinBox { background:#11141a; border:1px solid #383e49; padding:5px; border-radius:5px; }"
                      "QSpinBox:disabled, QComboBox:disabled, QCheckBox:disabled { color:#858fa0; }"
                      "QLabel#details { color:#b9c4d3; }");
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(16,16,16,16);
        layout->setSpacing(18);
        auto *pane = new QScrollArea;
        pane->setWidgetResizable(true);
        auto *page = new QWidget;
        page->setObjectName("encoding");
        page->setStyleSheet("QWidget#encoding { background:#1a1d24; border-radius:8px; }");
        pane->setWidget(page);
        pane->setMinimumWidth(330);
        layout->addWidget(pane, 4);
        auto *form = new QFormLayout(page);
        form->setContentsMargins(14,14,14,14);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setVerticalSpacing(9);
        auto *heading = new QLabel("导出设置");
        heading->setObjectName("heading");
        form->addRow(heading);
        profiles = new QComboBox;
        profiles->addItems({"工程设置", "抖音 · 竖屏 1080p", "哔哩哔哩 · 横屏 1080p",
                            "微信视频号 · 竖屏 1080p", "YouTube · 横屏 4K", "GIF · 轻量预览"});
        form->addRow("应用预设", profiles);
        format = new QComboBox;
        for (const QString &s : QStringList{"mp4","mov","mkv","webm","gif","mp3","wav","m4a","flac"})
            format->addItem(s.toUpper(), s);
        format->addItem("PNG 序列（独立文件夹）","png");
        form->addRow("文件格式", format);
        alpha=new QCheckBox("保留透明通道（MOV / PNG）");
        form->addRow("",alpha);
        encoder = new QComboBox;
        form->addRow("视频编码", encoder);
        fallback = new QCheckBox("硬件编码失败后用 CPU 重试");
        fallback->setChecked(true);
        form->addRow("", fallback);
        hardwareDecode=new QCheckBox("优先使用硬件解码视频，失败时重试软件解码");
        form->addRow("",hardwareDecode);
        auto *resolution = new QHBoxLayout;
        widthBox = number(2, 8192, source.width, 2);
        heightBox = number(2, 8192, source.height, 2);
        resolution->addWidget(widthBox);
        auto *times = new QLabel("×");
        times->setAlignment(Qt::AlignCenter);
        times->setFixedWidth(18);
        resolution->addWidget(times);
        resolution->addWidget(heightBox);
        form->addRow("分辨率", resolution);
        fps = new QDoubleSpinBox;
        fps->setDecimals(3);
        fps->setRange(1,120);
        fps->setValue(source.fps);
        fps->setToolTip("23.976、29.970、59.940 和 119.880 自动使用精确的 NTSC 分数帧率");
        fps->setSuffix(" fps");
        form->addRow("帧率", fps);
        speed = new QComboBox;
        speed->addItem("最快", "ultrafast");
        speed->addItem("快速", "veryfast");
        speed->addItem("平衡", "medium");
        speed->addItem("精细", "slow");
        speed->setCurrentIndex(1);
        form->addRow("编码速度", speed);
        videoRate = number(0,1000000,0,500);
        videoRate->setSpecialValueText("自动 · 按画质");
        videoRate->setSuffix(" kbps");
        form->addRow("视频码率", videoRate);
        quality = number(0,51,18);
        quality->setToolTip("数值越小，画质越高。指定视频码率后不再使用画质参数。");
        form->addRow("画质参数", quality);
        audioRate = number(32, 320, 192, 32);
        audioRate->setSuffix(" kbps");
        form->addRow("音频码率", audioRate);
        range = new QComboBox;
        range->addItem("完整时间线", "all");
        if (source.rangeIn >= 0 && source.rangeIn < source.rangeOut && source.rangeOut <= source.duration())
            range->addItem("时间线标记区间", "marked");
        range->addItem("自定义起止时间", "custom");
        form->addRow("导出范围", range);
        auto makeTime = [&] {
            auto *box = new QDoubleSpinBox;
            box->setDecimals(3);
            box->setRange(0, source.duration()/1000.);
            box->setSingleStep(.1);
            box->setSuffix(" 秒");
            return box;
        };
        first = makeTime();
        last = makeTime();
        last->setValue(source.duration()/1000.);
        form->addRow("起点", first);
        form->addRow("终点", last);

        subMode=new QComboBox;
        subMode->setObjectName("subtitleMode");
        subMode->addItems({"烧录到画面","同名外挂 SRT","内封可关闭字幕","不输出 T1"});
        form->addRow("T1 字幕",subMode);
        title=new QLineEdit;
        artist=new QLineEdit;
        cover=new QLineEdit;
        cover->setPlaceholderText("MP4、MP3、M4A");
        auto *pickCover=new QPushButton("浏览");
        auto *artwork=new QHBoxLayout;
        artwork->addWidget(cover); artwork->addWidget(pickCover);
        form->addRow("作品标题",title);
        form->addRow("作者",artist);
        form->addRow("封面图片",artwork);
        inspect=new QCheckBox("发布前检测黑帧、停帧和静音");
        inspect->setToolTip("额外解码一次成片，双击已完成任务查看检测报告。");
        form->addRow("",inspect);
        auto *saveProfile=new QPushButton("保存当前预设…");
        form->addRow("",saveProfile);
        connect(pickCover,&QPushButton::clicked,this,[this]{
            const auto file=QFileDialog::getOpenFileName(this,"选择封面",{},"图片 (*.png *.jpg *.jpeg)");
            if(!file.isEmpty()) cover->setText(file);
        });
        auto *right = new QVBoxLayout;
        layout->addLayout(right, 5);
        auto *saveForm = new QFormLayout;
        name = new QLineEdit(projectPath.isEmpty() ? "未命名视频" : QFileInfo(projectPath).completeBaseName());
        name->setPlaceholderText("不含扩展名");
        saveForm->addRow("文件名", name);
        folder = new QLineEdit;
        folder->setReadOnly(true);
        auto location = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if (!QDir(location).exists()) location = QDir::homePath();
        folder->setText(QDir::toNativeSeparators(location));
        auto *browse = new QPushButton("浏览…");
        auto *target = new QHBoxLayout;
        target->addWidget(folder);
        target->addWidget(browse);
        saveForm->addRow("保存到", target);
        right->addLayout(saveForm);
        estimate = new QLabel;
        estimate->setObjectName("now");
        estimate->setWordWrap(true);
        right->addWidget(estimate);
        auto *tip = new QLabel("同名文件自动编号。每个任务保留加入时的设置。");
        tip->setObjectName("muted");
        tip->setWordWrap(true);
        right->addWidget(tip);
        auto *tools = new QHBoxLayout;
        add = new QPushButton("加入队列");
        extra = new QPushButton("批量添加工程…");
        extra->setToolTip("“工程设置”按各工程画布和帧率导出。其他预设统一使用当前参数。");
        remove = new QPushButton("移除");
        for (auto *b : {add, extra, remove}) tools->addWidget(b);
        right->addLayout(tools);
        auto *batch=new QPushButton("批量任务");
        auto *menu=new QMenu(batch);
        batch->setMenu(menu);
        menu->addAction("按时间标记分段加入",this,[this]{enqueueParts(0);})
            ->setObjectName("enqueueMarkers");
        menu->addAction("多分辨率加入（原尺寸、1080p、720p）",this,[this]{enqueueParts(1);});
        menu->addAction("每条有声轨分别加入 WAV",this,[this]{enqueueParts(2);})
            ->setObjectName("enqueueAudioTracks");
        menu->addSeparator();
        menu->addAction("保存未完成队列…",this,[this]{saveQueue();});
        menu->addAction("载入队列…",this,[this]{loadQueue();});
        auto *tools2=new QHBoxLayout;
        retry=new QPushButton("重试");
        pause=new QPushButton("暂停");
        pause->setObjectName("pauseExport");
        pause->setToolTip("完成当前渲染分段后暂停，保留已渲染部分。");
        background=new QPushButton("后台运行");
        background->setObjectName("backgroundExport");
        background->setVisible(backgroundAllowed);
        for(auto *b:{batch,retry,pause,background}) tools2->addWidget(b);
        right->addLayout(tools2);
        shutdown=new QCheckBox("全部成功后自动关机（倒计时 60 秒）",this);
        shutdown->setObjectName("shutdownOnSuccess");
#ifdef Q_OS_WIN
        right->addWidget(shutdown);
        connect(shutdown,&QCheckBox::clicked,this,[this](bool on) {
            if(on && QMessageBox::question(this,"启用自动关机",
                "所有任务成功后将倒计时 60 秒并请求系统关机。请先保存其他程序中的工作。要为本次队列启用吗？",
                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) shutdown->setChecked(false);
        });
#else
        shutdown->hide();
#endif
        connect(background,&QPushButton::clicked,this,[this]{ if(running) {if(isModal()) done(23); else showMinimized();} });
        connect(pause,&QPushButton::clicked,this,[this]{
            paused=!paused;
            pause->setText(paused?"继续":"暂停");
            exporter.pauseBetweenParts(paused);
            if(paused) status->setText("完成当前分段后暂停");
            else if(betweenJobs) next();
        });
        connect(retry,&QPushButton::clicked,this,[this]{
            int i=jobs->currentRow();
            if(running || i<0) return;
            auto &job=queue[i];
            if(job.state!=Job::Failed && job.state!=Job::Cancelled) return;
            job.state=Job::Waiting; job.detail="等待重试";
            jobs->item(i)->setForeground(jobs->palette().text());
            updateRow(i);updateControls();
        });
        jobs = new QListWidget;
        jobs->setTextElideMode(Qt::ElideMiddle);
        jobs->setMinimumWidth(270);
        right->addWidget(jobs, 1);
        detail = new QLabel;
        detail->setObjectName("details");
        detail->setTextFormat(Qt::PlainText);
        detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        detail->setFixedHeight(42);
        detail->setWordWrap(true);
        right->addWidget(detail);
        progress = new QProgressBar;
        progress->setRange(0,100);
        progress->setValue(0);
        right->addWidget(progress);
        status = new QLabel("正在检测可用编码器…");
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        right->addWidget(status);
        auto *bottom = new QHBoxLayout;
        open = new QPushButton("打开目录");
        cancel = new QPushButton("停止队列");
        start = new QPushButton("开始导出");
        start->setObjectName("accent");
        start->setDefault(true);
        bottom->addWidget(open);
        bottom->addStretch();
        bottom->addWidget(cancel);
        bottom->addWidget(start);
        right->addLayout(bottom);
        name->setObjectName("exportName");
        folder->setObjectName("exportFolder");
        format->setObjectName("exportFormat");
        encoder->setObjectName("exportEncoder");
        add->setObjectName("enqueue");
        cancel->setObjectName("cancelQueue");
        jobs->setObjectName("exportQueue");

        connect(browse, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getExistingDirectory(this, "选择导出目录", folder->text());
            if (!path.isEmpty()) folder->setText(QDir::toNativeSeparators(path));
        });
        connect(open, &QPushButton::clicked, this, [this] {
            const auto row = jobs->currentRow();
            const auto path = row < 0 ? folder->text() : QFileInfo(queue.at(row).target).absolutePath();
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        });
        auto loadProfiles=[this] {
            while(profiles->count()>6) profiles->removeItem(6);
            const auto presets=QSettings().value("export/presets").toMap();
            for(auto it=presets.cbegin();it!=presets.cend();++it) profiles->addItem("自定义 · "+it.key(),it.value());
        };
        loadProfiles();
        connect(saveProfile,&QPushButton::clicked,this,[this,loadProfiles] {
            bool ok=false;
            const auto label=QInputDialog::getText(this,"保存导出预设","预设名",QLineEdit::Normal,{},&ok).trimmed();
            if(!ok || label.isEmpty()) return;
            auto presets=QSettings().value("export/presets").toMap();
            if(presets.contains(label) && QMessageBox::question(this,"预设已存在","替换原预设？")!=QMessageBox::Yes) return;
            auto o=settings();
            o.title.clear();o.cover.clear();o.author.clear();
            auto s=encodeOptions(o);
            s["format"]=suffix();
            auto data=QJsonDocument(s).toJson(QJsonDocument::Compact);
            presets[label]=data;
            QSettings().setValue("export/presets",presets);
            loadProfiles();
            profiles->setCurrentIndex(profiles->findText("自定义 · "+label));
        });
        connect(profiles,&QComboBox::activated,this,[this](int i) {
            if(i<6) {alpha->setChecked(false);applyProfile(i);return;}
            const auto json=QJsonDocument::fromJson(profiles->currentData().toByteArray()).object();
            auto o=decodeOptions(json);
            format->setCurrentIndex(qMax(0,format->findData(json["format"].toString())));
            alpha->setChecked(o.alpha);
            if(o.width && o.height && o.fps) {
                widthBox->setValue(o.width); heightBox->setValue(o.height);fps->setValue(o.fps);
            }
            if(encoder->findData(o.encoder)>=0) encoder->setCurrentIndex(encoder->findData(o.encoder));
            hardwareDecode->setChecked(o.hardwareDecode);fallback->setChecked(o.fallback);quality->setValue(o.crf);videoRate->setValue(o.videoKbps);
            audioRate->setValue(o.audioKbps);speed->setCurrentIndex(speed->findData(o.preset));
            subMode->setCurrentIndex(int(o.subtitles));inspect->setChecked(o.inspect);
            updateControls();
        });
        connect(alpha,&QCheckBox::toggled,this,[this]{updateEncoders();});
        connect(format, &QComboBox::currentIndexChanged, this, [this]{ updateEncoders(); });
        connect(encoder, &QComboBox::currentIndexChanged, this, [this]{ updateControls(); });
        connect(range, &QComboBox::currentIndexChanged, this, [this] {
            const auto selected = range->currentData().toString();
            if (selected == "all") {
                first->setValue(0);
                last->setValue(source.duration()/1000.);
            } else if (selected == "marked") {
                first->setValue(source.rangeIn/1000.);
                last->setValue(source.rangeOut/1000.);
            }
            updateControls();
        });
        for (auto *box : {widthBox,heightBox,videoRate,audioRate,quality})
            connect(box, &QSpinBox::valueChanged, this, [this]{ updateControls(); });
        for (auto *box : {first,last,fps})
            connect(box, &QDoubleSpinBox::valueChanged, this, [this]{ updateControls(); });
        connect(add, &QPushButton::clicked, this, [this]{ appendCurrent(); });
        connect(extra, &QPushButton::clicked, this, [this]{ appendProjects(); });
        connect(remove, &QPushButton::clicked, this, [this] {
            const int row = jobs->currentRow();
            if (row < 0 || running) return;
            delete jobs->takeItem(row);
            queue.removeAt(row);
            updateControls();
        });
        connect(jobs, &QListWidget::currentRowChanged, this, [this]{ updateControls(); });
        connect(jobs, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *entry) {
            auto *box = new QMessageBox(QMessageBox::Information, "任务信息", entry->toolTip(),
                                        QMessageBox::Ok, this);
            box->setTextFormat(Qt::PlainText);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        });
        connect(start, &QPushButton::clicked, this, [this] {
            if (running || (!pending() && !appendCurrent())) return;
            running = true;
            setProperty("activeExport",true);
            paused=false; pause->setText("暂停");
            stopRequested = false;
            updateControls();
            next();
        });
        connect(cancel, &QPushButton::clicked, this, [this]{ stopQueue(); });
        connect(&exporter, &Exporter::progress, this, [this](int value) {
            if (value == 0) elapsed.restart();
            progress->setValue(value);
            QString eta;
            if (value > 0 && value < 100 && elapsed.elapsed() >= 1000)
                eta = "    剩余约 " + timeCode(elapsed.elapsed()*(100-value)/value).section('.',0,0);
            progress->setFormat("%p%" + eta);
        });
        connect(&exporter, &Exporter::status, status, &QLabel::setText);
        connect(&exporter, &Exporter::finished, this, [this](bool ok, const QString &message) {
            auto &item = queue[current];
            const auto result = work ? work->filePath("result." + QFileInfo(item.target).suffix()) : QString{};
            QString info = message;
            if (ok) {
                // Even if a new file appears during encoding, never replace it.
                bool sidecar=item.options.subtitles==ExportOptions::External;
                const auto targetInfo=QFileInfo(item.target);
                const auto targetSrt=targetInfo.absoluteDir().filePath(targetInfo.completeBaseName()+".srt");
                const auto tempSrt=work->filePath("result.srt");
                const bool publishedSidecar= !sidecar || QFile::rename(tempSrt,targetSrt);
                if (!publishedSidecar || !(item.options.sequence ? QDir().rename(result,item.target) : QFile::rename(result, item.target))) {
                    if(sidecar && publishedSidecar) QFile::rename(targetSrt,tempSrt);
                    ok = false;
                    info = "无法发布文件。目标已存在或不可写，请更改保存位置后再试。";
                } else {
                    info.replace(QDir::toNativeSeparators(result), QDir::toNativeSeparators(item.target));
                }
            }
            finishItem(ok, info);
        });
        updateEncoders();
        auto *watcher = new QFutureWatcher<QStringList>(this);
        connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this,watcher] {
            available = watcher->result();
            watcher->deleteLater();
            detected = true;
            updateEncoders();
            if (!running) status->setText(available.isEmpty() ? "未检测到可用的视频编码器，可选择音频或 GIF。" :
                                          QString("可用视频编码器 %1 个").arg(available.size()));
        });
        watcher->setFuture(QtConcurrent::run([path = ffmpeg]{ return Exporter::availableEncoders(path); }));
    }

private:
    const Project source;
    const QString ffmpeg;
    QComboBox *profiles, *format, *encoder, *speed, *range;
    QSpinBox *widthBox, *heightBox, *videoRate, *audioRate, *quality;
    QDoubleSpinBox *first, *last, *fps;
    QCheckBox *hardwareDecode, *fallback, *alpha, *inspect, *shutdown;
    QComboBox *subMode;
    QLineEdit *title,*artist,*cover;
    QPushButton *retry,*pause,*background;
    bool paused=false, betweenJobs=false, backgroundAllowed=false;
    QLineEdit *name, *folder;
    QLabel *estimate, *detail, *status;
    QPushButton *add, *extra, *remove, *start, *cancel, *open;
    QListWidget *jobs;
    QProgressBar *progress;
    QStringList available;
    bool detected = false, running = false, stopRequested = false;
    int current = -1;
    QVector<Job> queue;
    QElapsedTimer elapsed;
    std::unique_ptr<QTemporaryDir> work;
    Exporter exporter;

    QString suffix() const { return format->currentData().toString(); }
    bool hasVideo() const { return format->currentIndex() < 5 || suffix()=="png"; }
    bool encodedVideo() const { return hasVideo() && suffix()!="gif" && suffix()!="png" && !(alpha->isChecked() && suffix()=="mov"); }
    int pending() const {
        int count = 0;
        for (const auto &job : queue) if (job.state == Job::Waiting) ++count;
        return count;
    }

    void updateEncoders() {
        const QString old = encoder->currentData().toString();
        const QSignalBlocker block(encoder);
        encoder->clear();
        if (!encodedVideo()) encoder->addItem(suffix()=="png"?"PNG 序列":suffix()=="mov"?"QuickTime Animation":suffix() == "gif" ? "GIF 动图" : "仅音频");
        else {
            for (const auto &id : std::as_const(available)) {
                const bool av1 = id.contains("av1");
                if (suffix() == "webm" && !av1 && id != "libvpx-vp9") continue;
                if (suffix() != "webm" && id == "libvpx-vp9") continue;
                if (suffix() == "mov" && av1) continue;
                encoder->addItem(displayEncoder(id), id);
            }
            if (!encoder->count()) encoder->addItem(detected ? "无可用编码器" : "正在检测…");
            else if (encoder->findData(old) >= 0) encoder->setCurrentIndex(encoder->findData(old));
            else if (suffix() == "webm" && encoder->findData("libvpx-vp9") >= 0)
                encoder->setCurrentIndex(encoder->findData("libvpx-vp9"));
        }
        updateControls();
    }

    void applyProfile(int index) {
        const bool portrait = index == 1 || index == 3;
        format->setCurrentIndex(index == 5 ? 4 : 0);
        if (encoder->findData("libx264") >= 0) encoder->setCurrentIndex(encoder->findData("libx264"));
        widthBox->setValue(index == 0 ? source.width : index == 4 ? 3840 : portrait ? 1080 : 1920);
        heightBox->setValue(index == 0 ? source.height : index == 4 ? 2160 : portrait ? 1920 : 1080);
        if (index == 5) {
            const double ratio = qMin(1., 640. / qMax(source.width,source.height));
            widthBox->setValue(qMax(2, int(source.width * ratio / 2)*2));
            heightBox->setValue(qMax(2, int(source.height * ratio / 2)*2));
        }
        fps->setValue(index == 5 ? 12 : index == 0 ? source.fps : 30);
        videoRate->setValue(index == 4 ? 35000 : index == 2 ? 12000 : portrait ? 8000 : 0);
        audioRate->setValue(192);
        quality->setValue(18);
        speed->setCurrentIndex(1);
        updateControls();
    }

    ExportOptions settings() const {
        ExportOptions o;
        o.encoder = encoder->currentData().toString();
        if (hasVideo()) {
            o.width = widthBox->value();
            o.height = heightBox->value();
            o.fps = fps->value();
        }
        o.startMs = qRound64(first->value()*1000.);
        o.endMs = qRound64(last->value()*1000.);
        o.crf = quality->value();
        o.videoKbps = encodedVideo() ? videoRate->value() : 0;
        o.audioKbps = audioRate->value();
        o.preset = speed->currentData().toString();
        o.fallback = fallback->isChecked();
        o.hardwareDecode=hardwareDecode->isChecked();
        o.alpha=(suffix()=="mov" || suffix()=="png") && alpha->isChecked();
        o.sequence=suffix()=="png";
        o.inspect=inspect->isChecked() && !o.sequence;
        if(!o.sequence && suffix()!="gif") {o.title=title->text(); o.author=artist->text();}
        if(QStringList{"mp4","m4a","mp3"}.contains(suffix())) o.cover=cover->text().trimmed();
        if(hasVideo()) o.subtitles=ExportOptions::SubtitleMode(subMode->currentIndex());
        return o;
    }

    void updateControls() {
        const auto o = settings();
        const bool video = hasVideo(), encode = encodedVideo();
        const auto ext = suffix();
        encoder->setEnabled(encode);
        alpha->setEnabled(ext=="mov" || ext=="png");
        subMode->setEnabled(video);
        inspect->setEnabled(!o.sequence);
        cover->setEnabled(QStringList{"mp4","m4a","mp3"}.contains(ext));
        title->setEnabled(!o.sequence && ext!="gif"); artist->setEnabled(title->isEnabled());
        shutdown->setEnabled(!running);
        pause->setEnabled(running && !stopRequested);background->setEnabled(running && backgroundAllowed);
        hardwareDecode->setEnabled(video);
        fallback->setEnabled(encode && o.encoder.contains('_'));
        fps->setEnabled(video);
        for (auto *box : {widthBox,heightBox}) box->setEnabled(video);
        quality->setEnabled(encode && !o.videoKbps);
        videoRate->setEnabled(encode);
        speed->setEnabled(encode);
        audioRate->setEnabled(ext != "gif" && ext != "wav" && ext != "flac");
        first->setEnabled(range->currentData().toString() == "custom");
        last->setEnabled(first->isEnabled());
        const bool ready = (!encode || !o.encoder.isEmpty()) && (!video || (!(o.width%2) && !(o.height%2)));
        const bool valid = ready && o.startMs < o.endMs;
        const int count = pending();
        add->setEnabled(valid && !running);
        extra->setEnabled(ready && !running);
        start->setEnabled(!running && (valid || count));
        start->setText(count ? QString("执行队列 (%1)").arg(count) : "开始导出");
        cancel->setEnabled(running && !stopRequested);
        const int row = jobs->currentRow();
        remove->setEnabled(!running && row >= 0);
        retry->setEnabled(!running && row>=0 && row<queue.size() &&
            (queue.at(row).state==Job::Cancelled || queue.at(row).state==Job::Failed));
        detail->setText(row >= 0 && row < queue.size() ? queue.at(row).detail : QString{});
        if (video && (o.width%2 || o.height%2)) estimate->setText("宽度和高度需要是偶数");
        else if (o.endMs <= o.startMs) estimate->setText("终点应晚于起点");
        else {
            const double audio = ext == "gif" ? 0 : ext == "wav" ? 1536 : ext == "flac" ? 900 : o.audioKbps;
            const double factor = ext == "gif" ? 2. : .15*qPow(2., (18-o.crf)/6.);
            const double rate = !video ? 0 : o.videoKbps ? o.videoKbps :
                                double(o.width)*o.height*o.fps*factor/1000.;
            const double bytes = (o.sequence || o.alpha) ? double(o.width)*o.height*4*o.fps*(o.endMs-o.startMs)/1000. :
                (rate+audio)*(o.endMs-o.startMs)/8.;
            estimate->setText(QString("%1    预计约 %2 MB").arg(timeCode(o.endMs-o.startMs))
                              .arg(bytes/1000000., 0, 'f', 2));
            estimate->setToolTip("大小按时长和码率估算，自动画质、GIF 及无损压缩的实际大小依画面和声音复杂度变化。");
        }
    }

    bool appendCurrent(int mode=-1) {
        auto base = name->text().trimmed();
        if (base.endsWith("." + suffix(), Qt::CaseInsensitive)) base.chop(suffix().size()+1);
        static const QRegularExpression invalid(R"([<>:"/\\|?*\x00-\x1f])");
        if (base.isEmpty() || invalid.match(base).hasMatch() || base.endsWith('.')) {
            QMessageBox::warning(this, "检查文件名", "请填写有效的文件名，不要包含路径或特殊符号。");
            return false;
        }
        if(mode>=0) enqueueParts(mode,base);
        else append(source, settings(), base);
        return true;
    }

    void enqueueParts(int mode,const QString &base={}) {
        if(running || !add->isEnabled()) return;
        if(base.isEmpty()) {appendCurrent(mode);return;}
        auto o=settings();
        if(mode==0) {
            QVector<qint64> points{o.startMs,o.endMs};
            for(auto t:source.markers) if(t>o.startMs && t<o.endMs) points<<t;
            std::sort(points.begin(),points.end());
            points.erase(std::unique(points.begin(),points.end()),points.end());
            if(points.size()<3) {status->setText("请先在导出区间内按 M 添加标记");return;}
            // Walk the sorted T1 intervals once. A segment without dialogue still
            // needs a movie, but neither an empty SRT nor an empty mux input.
            const bool separate=o.subtitles==ExportOptions::External || o.subtitles==ExportOptions::Embed;
            QVector<QPair<qint64,int>> cues;
            if (separate && !source.tracks.at(3).hidden) cues=source.subtitleRows(3);
            int cue=0, omitted=0;
            for(int i=1;i<points.size();++i) {
                auto part=o;
                part.startMs=points.at(i-1); part.endMs=points.at(i);
                if (separate) {
                    while (cue<cues.size() && cues.at(cue).first+source.clips.at(cues.at(cue).second).duration()<=part.startMs)
                        ++cue;
                    if (cue==cues.size() || cues.at(cue).first>=part.endMs) {
                        part.subtitles=ExportOptions::Omit;
                        ++omitted;
                    }
                }
                append(source,part,base+QString("-%1").arg(i,3,10,QChar('0')));
            }
            if (omitted) status->setText(QString("%1 段没有可见的 T1 字幕，将只导出音画").arg(omitted));
        } else if(mode==1) {
            if(!hasVideo()) {status->setText("请选择视频格式");return;}
            int width=o.width,height=o.height;
            QSet<int> done;
            for(int side:{qMin(width,height),1080,720}) {
                if(done.contains(side)) continue;
                done.insert(side);
                double factor=side/double(qMin(width,height));
                o.width=qMax(2,qRound(width*factor/2)*2); o.height=qMax(2,qRound(height*factor/2)*2);
                if(o.width>8192 || o.height>8192) continue;
                append(source,o,base+"-"+QString::number(side)+"p");
            }
        } else {
            o.alpha=o.sequence=false; o.width=o.height=o.fps=0; o.cover.clear();
            o.subtitles=ExportOptions::Burn;
            QSet<int> used;
            for(const auto &clip:source.clips)
                if(clip.media.hasAudio && !clip.freeze) used.insert(clip.track);
            if(used.isEmpty()) { status->setText("工程没有音频"); return; }
            for(int i=0;i<source.tracks.size();++i) if(used.contains(i)) {
                auto stem=source;
                // An existing mixer solo would otherwise silence every other stem.
                for(int j=0;j<stem.tracks.size();++j) {
                    stem.tracks[j].fx.remove("solo");
                    stem.tracks[j].muted=j!=i;
                }
                append(stem,o,base+QString("-track-%1").arg(i+1),"wav");
            }
        }
    }

    // Queue snapshots are user-triggered and contain references, never copies
    // of source files. Opening a snapshot always uses the current output folder.
    void saveQueue() {
        const auto root=QFileDialog::getExistingDirectory(this,"保存未完成任务到独立队列文件夹");
        if(root.isEmpty()) return;
        QTemporaryDir snapshot(QDir(root).filePath("LumaCut-Queue-XXXXXX"));
        if(!snapshot.isValid()) {status->setText("目录不可写");return;}
        QJsonArray list;
        for(const auto &job:std::as_const(queue)) {
            if(job.state==Job::Done) continue;
            QString error;
            if(!job.project.save(snapshot.filePath(QString::number(list.size())+".lcproj"),error)) {
                status->setText(error);return;
            }
            QJsonObject obj=encodeOptions(job.options);
            obj["file"]=QFileInfo(job.target).fileName();
            list.append(obj);
        }
        if(list.isEmpty()) {status->setText("没有未完成任务");return;}
        QSaveFile index(snapshot.filePath("任务.lcqueue"));
        const auto json=QJsonDocument(list).toJson(QJsonDocument::Compact);
        if(!index.open(QIODevice::WriteOnly) || index.write(json)!=json.size() || !index.commit()) {
            status->setText("保存队列失败");return;
        }
        snapshot.setAutoRemove(false);
        status->setText("队列已保存到 "+QDir::toNativeSeparators(snapshot.path()));
    }

    void loadQueue() {
        if(running) {status->setText("请等待当前队列完成");return;}
        const auto path=QFileDialog::getOpenFileName(this,"选择队列文件",{},"LumaCut 队列 (*.lcqueue)");
        if(path.isEmpty()) return;
        QFile index(path);
        if(!index.open(QIODevice::ReadOnly) || index.size()>8*1024*1024) {status->setText("无法读取队列");return;}
        const auto jobsToLoad=QJsonDocument::fromJson(index.readAll()).array();
        if(jobsToLoad.isEmpty() || jobsToLoad.size()>5000) {status->setText("队列格式无效或任务过多");return;}
        const auto dir=QFileInfo(path).absoluteDir();
        int restored=0;
        for(int i=0;i<jobsToLoad.size();++i) {
            const auto obj=jobsToLoad.at(i).toObject();
            const auto name=obj["file"].toString();
            if(name.isEmpty() || name.contains(QRegularExpression(R"([<>:"/\\|?*\x00-\x1f])"))) continue;
            const QFileInfo file(name);
            if(format->findData(file.suffix())<0 || file.completeBaseName().isEmpty()) continue;
            Project p;
            QString error;
            if(!p.load(dir.filePath(QString::number(i)+".lcproj"),error) || p.clips.isEmpty()) continue;
            auto o=decodeOptions(obj);
            if(o.sequence!=(file.suffix()=="png") || o.startMs<0 || o.endMs<=o.startMs || o.endMs>p.duration()) continue;
            append(p,o,file.completeBaseName(),file.suffix());
            ++restored;
        }
        status->setText(QString("已载入 %1 / %2 个任务，将写入当前保存目录").arg(restored).arg(jobsToLoad.size()));
    }

    void appendProjects() {
        const auto files = QFileDialog::getOpenFileNames(this, "批量添加工程", {}, "LumaCut 工程 (*.lcproj)");
        QStringList errors;
        for (const auto &file : files) {
            Project project;
            QString error;
            if (!project.load(file, error) || project.clips.isEmpty()) {
                errors << QFileInfo(file).fileName() + "  " + (error.isEmpty() ? "工程为空" : error);
                continue;
            }
            auto o=batchOptions(project,settings(),hasVideo() && profiles->currentIndex()==0);
            append(project, o, QFileInfo(file).completeBaseName());
        }
        if (!errors.isEmpty()) QMessageBox::warning(this, "部分工程未加入", errors.mid(0,6).join('\n'));
    }

    void append(const Project &project, const ExportOptions &o, const QString &base, QString ext={}) {
        if(ext.isEmpty()) ext=suffix();
        QDir location(folder->text());
        QString target;
        for (int i = 0;; ++i) {
            const auto tag = i ? QString(" (%1)").arg(i) : QString{};
            target = location.absoluteFilePath(base + tag + "." + ext);
            if (QFileInfo::exists(target)) continue;
            const auto sidecar=location.absoluteFilePath(base+tag+".srt");
            if(o.subtitles==ExportOptions::External && QFileInfo::exists(sidecar)) continue;
            bool duplicate = false;
            if(o.subtitles==ExportOptions::External) for(const auto &other:std::as_const(queue)) {
                const auto path=QFileInfo(other.target);
                if(other.options.subtitles==ExportOptions::External &&
                   !path.absoluteDir().filePath(path.completeBaseName()+".srt").compare(sidecar,Qt::CaseInsensitive))
                    duplicate=true;
            }
            for (const auto &job : std::as_const(queue))
                if (!job.target.compare(target, Qt::CaseInsensitive)) { duplicate = true; break; }
            if (!duplicate) break;
        }
        queue.append(Job{project, o, target, "等待导出"});
        jobs->addItem(QString{});
        const int row = jobs->count()-1;
        updateRow(row);
        jobs->setCurrentRow(row);
        updateControls();
    }

    void updateRow(int row) {
        const auto &item = queue.at(row);
        const auto &o = item.options;
        const QStringList states{"等待", "导出中", "完成", "失败", "取消"};
        auto *entry = jobs->item(row);
        QString summary = o.width ? QString("%1 × %2 · %3 fps · ").arg(o.width).arg(o.height).arg(o.fps) : "";
        summary += timeCode(o.endMs-o.startMs);
        entry->setText(QString("%1   %2\n%3").arg(states.at(item.state), QFileInfo(item.target).fileName(), summary));
        entry->setToolTip(QDir::toNativeSeparators(item.target) + "\n" + summary + "\n" + item.detail);
        if (item.state == Job::Failed) entry->setForeground(QColor("#ff9999"));
        if (item.state == Job::Done) entry->setForeground(QColor("#62ebc6"));
    }

#ifdef Q_OS_WIN
    void countdownShutdown() {
        // No /f or nonzero shutdown timeout: other applications may veto system
        // shutdown. The countdown runs entirely in the app and is cancellable.
        auto otherWork=[this] {
            if(auto *modal=QApplication::activeModalWidget(); modal && modal!=this) return true;
            if(!parentWidget()) return false;
            for(auto *w:parentWidget()->findChildren<QDialog *>("LumaCutExport"))
                if(w!=this && w->property("activeExport").toBool()) return true;
            return parentWidget()->isWindowModified() || parentWidget()->property("unsavedChanges").toBool();
        };
        if(otherWork()) {
            status->setText("已取消自动关机，仍有其他导出或未保存的工程");
            return;
        }
        showNormal();
        raise();
        activateWindow();
        QDialog prompt(this);
        prompt.setWindowTitle("自动关机");
        auto *layout=new QVBoxLayout(&prompt);
        auto *time=new QLabel("所有任务已完成。电脑将在 60 秒后关机。");
        auto *cancelButton=new QPushButton("取消关机");
        layout->addWidget(time);
        layout->addWidget(cancelButton);
        connect(cancelButton,&QPushButton::clicked,&prompt,&QDialog::reject);
        int remaining=60;
        QTimer tick;
        connect(&tick,&QTimer::timeout,&prompt,[&]{
            if(--remaining<=0) return prompt.accept();
            time->setText(QString("所有任务已完成。电脑将在 %1 秒后关机。").arg(remaining));
        });
        tick.start(1000);
        if(prompt.exec()!=QDialog::Accepted || remaining>0 || otherWork()) {
            status->setText("所有任务已完成，自动关机已取消");
            return;
        }
        const auto exe=QDir(qEnvironmentVariable("SystemRoot")).filePath("System32/shutdown.exe");
        if(!QProcess::startDetached(exe,{"-s","-t","0"})) status->setText("系统拒绝了关机请求");
    }
#endif

    void next() {
        if (!running) return;
        betweenJobs=paused && !stopRequested;
        if(betweenJobs) {status->setText("队列已暂停"); return;}
        current = -1;
        for (int i=0; i<queue.size(); ++i)
            if (queue.at(i).state == Job::Waiting) { current=i; break; }
        if (current < 0 || stopRequested) {
            running = false;
            setProperty("activeExport",false);
            int ok = 0, failed = 0;
            for (const auto &job : std::as_const(queue)) {
                if (job.state == Job::Done) ++ok;
                if (job.state == Job::Failed) ++failed;
            }
            status->setText(QString("%1    成功 %2 个，失败 %3 个，等待 %4 个")
                .arg(stopRequested ? "已停止" : "队列已完成").arg(ok).arg(failed).arg(pending()));
            updateControls();
#ifdef Q_OS_WIN
            const bool automatic=shutdown->isChecked();
            shutdown->setChecked(false);
            if(automatic && !stopRequested && !failed && ok>0 && ok==queue.size()) countdownShutdown();
#endif
            return;
        }
        auto &job = queue[current];
        job.state = Job::Active;
        job.detail = QDir::toNativeSeparators(job.target);
        updateRow(current);
        jobs->setCurrentRow(current);
        updateControls();
        auto dir = QFileInfo(job.target).absoluteDir();
        work = std::make_unique<QTemporaryDir>(dir.filePath(".lumacut-job-XXXXXX"));
        if (!work->isValid() || QFileInfo::exists(job.target))
            return finishItem(false, "目录不可写或目标文件已存在。");
        progress->setValue(0);
        progress->setFormat("%p%");
        elapsed.start();
        status->setText(QString("正在准备第 %1 个任务…").arg(current+1));
        exporter.start(job.project, work->filePath("result." + QFileInfo(job.target).suffix()), ffmpeg, job.options);
    }

    void finishItem(bool ok, const QString &message) {
        auto &job = queue[current];
        job.state = ok ? Job::Done : stopRequested ? Job::Cancelled : Job::Failed;
        job.detail = message;
        work.reset();
        updateRow(current);
        updateControls();
        QTimer::singleShot(0, this, [this]{ next(); });
    }

    void stopQueue() {
        stopRequested = true;
        exporter.cancel();
        if(betweenJobs) { next(); return; }
        cancel->setEnabled(false);
        status->setText("正在取消当前导出，后续任务保留在队列中…");
    }

    void reject() override {
        if (running) {
            stopQueue();
            return;
        }
        if (pending() && QMessageBox::question(this, "关闭导出窗口", "放弃未执行的任务？",
                   QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        QDialog::reject();
    }
};
} // namespace

void exportMovies(QWidget *parent, const Project &project, const QString &projectPath) {
    const auto tool = toolPath("ffmpeg");
    if (tool.isEmpty()) {
        QMessageBox::warning(parent, "无法导出", "请将 ffmpeg.exe 放在程序目录或加入 PATH。");
        return;
    }
    if (project.clips.isEmpty()) return;
    auto *dialog=new ExportDialog(parent,project,projectPath,tool);
    if(dialog->exec()==23 && parent) {
        dialog->setWindowTitle("后台导出 · 使用加入时的工程快照");
        dialog->setWindowModality(Qt::NonModal);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->showMinimized();
    } else delete dialog;
}

bool hasActiveExport(QWidget *parent) {
    if(!parent) return false;
    for(auto *window:parent->findChildren<QDialog *>("LumaCutExport"))
        if(window->property("activeExport").toBool()) return true;
    return false;
}
