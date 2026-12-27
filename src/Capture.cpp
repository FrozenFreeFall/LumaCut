#include "Capture.h"
#include "MediaReader.h"
#include "Preview.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <memory>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>

namespace {
// WASAPI timestamps are performance counter values in 100 ns units.
constexpr qint64 second = 10000000;
qint64 captureTime() {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return now.QuadPart / frequency.QuadPart * second
           + (now.QuadPart % frequency.QuadPart) * second / frequency.QuadPart;
}

template<class T>
struct ComPtr {
    T *ptr = nullptr;
    ComPtr() = default;
    ComPtr(const ComPtr &) = delete;
    ComPtr &operator=(const ComPtr &) = delete;
    ~ComPtr() { if (ptr) ptr->Release(); }
    T *operator->() const { return ptr; }
    void **address() { return reinterpret_cast<void **>(&ptr); }
};

struct RawAudio {
    QString path, format;
    int channels = 0, rate = 0;
};

// Capture from the default render endpoint via loopback, or from the default
// input endpoint. No virtual audio driver or "Stereo Mix" device is required.
class Endpoint {
public:
    RawAudio audio;
    ~Endpoint() { if (client.ptr) client->Stop(); }

    QString open(IMMDeviceEnumerator *devices, const QString &path, bool loopback) {
        ComPtr<IMMDevice> device;
        const auto flow = loopback ? eRender : eCapture;
        if (FAILED(devices->GetDefaultAudioEndpoint(flow, eConsole, &device.ptr)))
            return loopback ? "找不到默认扬声器或耳机。" : "找不到默认麦克风。";
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.address())))
            return "无法打开音频设备。";
        WAVEFORMATEX *mix = nullptr;
        if (FAILED(client->GetMixFormat(&mix))) return "无法读取音频格式。";
        std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> guard(mix, CoTaskMemFree);
        int tag = mix->wFormatTag;
        if (tag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22)
            tag = int(reinterpret_cast<WAVEFORMATEXTENSIBLE *>(mix)->SubFormat.Data1);
        const auto bits = mix->wBitsPerSample;
        if (tag == WAVE_FORMAT_IEEE_FLOAT && bits == 32) audio.format = "f32le";
        if (tag == WAVE_FORMAT_PCM && (bits == 16 || bits == 24 || bits == 32))
            audio.format = QString("s%1le").arg(int(bits));
        frameBytes = mix->nBlockAlign;
        audio.channels = mix->nChannels;
        audio.rate = int(mix->nSamplesPerSec);
        audio.path = path;
        if (audio.format.isEmpty() || audio.channels < 1 || audio.rate < 1 ||
            frameBytes != audio.channels * bits / 8)
            return "音频格式不受支持，请在 Windows 声音设置中选择 16 或 24 位 PCM。";
        const DWORD flags = loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, second/5, 0, mix, nullptr)) ||
            FAILED(client->GetService(__uuidof(IAudioCaptureClient), capture.address())))
            return "无法初始化录音，请检查设备、麦克风权限或独占模式。";
        file.setFileName(path);
        if (!file.open(QIODevice::WriteOnly)) return file.errorString();
        if (FAILED(client->Start())) return "音频设备启动失败。";
        return {};
    }

    QString drain(qint64 origin) {
        for (;;) {
            UINT32 frames = 0;
            if (FAILED(capture->GetNextPacketSize(&frames))) return "录音设备已断开。";
            if (!frames) return {};
            BYTE *data = nullptr;
            DWORD flags = 0;
            UINT64 qpc = 0;
            if (FAILED(capture->GetBuffer(&data, &frames, &flags, nullptr, &qpc)))
                return "读取音频失败。";
            // A silent output device may emit no packets for seconds. Preserve
            // those gaps, otherwise later system sounds would move forward.
            const auto when = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || !qpc
                ? captureTime() - qint64(frames)*second/audio.rate : qint64(qpc);
            const qint64 expected = qMax<qint64>(0, (when-origin)*audio.rate/second);
            bool ok = true;
            if (expected > written + audio.rate/100) ok = padTo(expected);
            if (ok && (flags & AUDCLNT_BUFFERFLAGS_SILENT)) ok = padTo(written + frames);
            else if (ok) {
                const qint64 bytes = qint64(frames)*frameBytes;
                ok = file.write(reinterpret_cast<const char *>(data), bytes) == bytes;
                written += frames;
            }
            if (FAILED(capture->ReleaseBuffer(frames))) return "音频设备读取中断。";
            if (!ok) return "无法保存录音，请检查磁盘空间。";
        }
    }

    bool finish(qint64 duration) {
        return padTo(duration*audio.rate/second) && file.flush();
    }

private:
    bool padTo(qint64 target) {
        static const char silence[65536]{};
        while (target > written) {
            const auto n = qMin<qint64>(target-written, sizeof(silence)/frameBytes);
            if (!n || file.write(silence, n*frameBytes) != n*frameBytes) return false;
            written += n;
        }
        return true;
    }
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    QFile file;
    qint64 written = 0;
    int frameBytes = 0;
};

class AudioWorker final : public QThread {
public:
    bool mic = false, system = false;
    QString folder;
    qint64 origin = 0;
    // Read only after wait() has joined the capture thread.
    QString error;
    QVector<RawAudio> streams;

    ~AudioWorker() override { requestInterruption(); wait(); }

protected:
    void run() override {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
            error = "无法初始化 Windows 音频服务。";
            return;
        }
        error = record();
        CoUninitialize();
    }
private:
    QString record() {
        ComPtr<IMMDeviceEnumerator> devices;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator), devices.address())))
            return "无法获取 Windows 音频设备。";
        Endpoint inputs[2];
        int count = 0;
        for (bool loopback : {false, true}) {
            if (loopback ? !system : !mic) continue;
            auto &item = inputs[count++];
            const auto path = QDir(folder).filePath(loopback ? "system.raw" : "mic.raw");
            const auto message = item.open(devices.ptr, path, loopback);
            if (!message.isEmpty()) return message;
            streams.append(item.audio);
        }
        while (!isInterruptionRequested()) {
            for (int i = 0; i < count; ++i) {
                const auto message = inputs[i].drain(origin);
                if (!message.isEmpty()) return message;
            }
            msleep(5);
        }
        const qint64 duration = captureTime() - origin;
        for (int i = 0; i < count; ++i)
            if (!inputs[i].finish(duration)) return "录音写入失败，请检查目标磁盘空间。";
        return {};
    }
};

QString nativeWindowTitle(HWND hwnd) {
    const int n = GetWindowTextLengthW(hwnd);
    if (n <= 0) return {};
    std::wstring title(size_t(n)+1, L'\0');
    const int size = GetWindowTextW(hwnd, title.data(), n+1);
    return QString::fromWCharArray(title.data(), size);
}

BOOL CALLBACK listWindow(HWND hwnd, LPARAM context) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || pid == GetCurrentProcessId()) return TRUE;
    const auto title = nativeWindowTitle(hwnd);
    if (!title.trimmed().isEmpty())
        reinterpret_cast<QComboBox *>(context)->addItem(title, quint64(reinterpret_cast<quintptr>(hwnd)));
    return TRUE;
}

class CaptureDialog final : public QDialog {
public:
    QString resultPath;
    explicit CaptureDialog(QWidget *parent,Preview *source=nullptr) : QDialog(parent), preview(source) {
        setWindowTitle("录音和录屏");
        setWindowFlag(Qt::WindowMinimizeButtonHint);
        setMinimumWidth(440);
        auto *box = new QVBoxLayout(this);
        box->setSpacing(12);
        auto *form = new QFormLayout;
        mode = new QComboBox;
        mode->addItems({"仅录音 · WAV", "录制桌面 · MP4", "录制指定窗口 · MP4"});
        form->addRow("录制方式", mode);
        windows = new QComboBox;
        windows->setMinimumContentsLength(18);
        windows->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        refresh = new QPushButton("刷新窗口");
        auto *targets = new QHBoxLayout;
        targets->addWidget(windows, 1);
        targets->addWidget(refresh);
        form->addRow("目标窗口", targets);
        mic = new QCheckBox("默认麦克风");
        mic->setChecked(true);
        system = new QCheckBox("系统播放的声音");
        splitAudio = new QCheckBox("将麦克风和系统声音保存为独立音流");
        cursor = new QCheckBox("录制鼠标指针");
        cursor->setChecked(true);
        form->addRow("声音", mic);
        form->addRow("", system);
        form->addRow("",splitAudio);
        form->addRow("画面", cursor);
        box->addLayout(form);
        auto *help = new QLabel("录屏为 30 fps。请保持目标窗口可见并使用耳机避免回声。\n"
                                "录制文件保存在你选择的位置，停止后自动导入。");
        help->setWordWrap(true);
        box->addWidget(help);
        status = new QLabel("准备就绪");
        box->addWidget(status);
        auto *buttons = new QHBoxLayout;
        start = new QPushButton("开始录制");
        stop = new QPushButton("停止并保存");
        cancel = new QPushButton("关闭");
        retake=new QPushButton("重录",this);
        for (auto *button : {start, stop, cancel}) buttons->addWidget(button);
        if(preview) {
            setWindowTitle("旁白录制 · A2 · "+timeCode(preview->position()));
            for(auto *control:QList<QWidget*>{mode,windows,mic,system,splitAudio,cursor,refresh}) control->hide();
            for(int i=0;i<form->rowCount();++i) form->setRowVisible(i,false);
            help->setText("开始后倒计时 3 秒，再同步播放和录制麦克风。请使用耳机，重录会丢弃本次未保存的录音。");
            buttons->insertWidget(2,retake);
            anchor=preview->position();
            connect(preview,&Preview::positionChanged,this,[this](qint64 pos){
                // Skip the leading wait if a proxy or a composite window still
                // had to be prepared before the playback clock actually moved.
                if(stage==Stage::Recording && skipLead<0 && pos>anchor)
                    skipLead=qMax(0.,(captureTime()-origin)/double(second)-(pos-anchor)/1000.);
            });
            connect(retake,&QPushButton::clicked,this,[this]{
                if(stage!=Stage::Recording) return;
                clean();countDown();
            });
        } else retake->hide();
        box->addLayout(buttons);
        connect(start, &QPushButton::clicked, this, [this]{ begin(); });
        connect(stop, &QPushButton::clicked, this, [this]{ finish(); });
        connect(cancel, &QPushButton::clicked, this, &CaptureDialog::reject);
        connect(refresh, &QPushButton::clicked, this, [this]{ updateWindows(); });
        connect(mode, &QComboBox::currentIndexChanged, this, [this] {
            updateControls();
            if (mode->currentIndex() == 2) updateWindows();
        });
        connect(&process, &QProcess::readyReadStandardError, this, [this] {
            diagnostics = (diagnostics + process.readAllStandardError()).right(2048);
        });
        connect(&timer, &QTimer::timeout, this, [this]{ tick(); });
        for(auto *cb:{mic,system}) connect(cb,&QCheckBox::toggled,this,[this]{updateControls();});
        updateControls();
    }
    ~CaptureDialog() override { clean(); }

private:
    enum class Stage { Idle, Countdown, Recording, Stopping, Mixing };
    Stage stage = Stage::Idle;
    QComboBox *mode, *windows;
    QCheckBox *mic, *system, *cursor,*splitAudio;
    QPushButton *refresh, *start, *stop, *cancel,*retake;
    QLabel *status;
    std::unique_ptr<QTemporaryDir> work;
    std::unique_ptr<AudioWorker> audio;
    QProcess process;
    QTimer timer;
    QString target, screen, completed;
    qint64 origin = 0, end = 0;
    QByteArray diagnostics;
    Preview *preview=nullptr;
    qint64 anchor=0;
    double skipLead=-1.;

    void updateControls() {
        const bool idle = stage == Stage::Idle;
        mode->setEnabled(idle);
        windows->setEnabled(idle && mode->currentIndex() == 2);
        refresh->setEnabled(windows->isEnabled());
        mic->setEnabled(idle);
        system->setEnabled(idle);
        splitAudio->setEnabled(idle&&mode->currentIndex()!=0&&mic->isChecked()&&system->isChecked());
        cursor->setEnabled(idle && mode->currentIndex() != 0);
        start->setEnabled(idle);
        stop->setEnabled(stage == Stage::Recording);
        retake->setEnabled(stage==Stage::Recording);
        cancel->setText(idle ? "关闭" : "取消并丢弃");
    }

    void updateWindows() {
        windows->clear();
        EnumWindows(listWindow, reinterpret_cast<LPARAM>(windows));
    }

    void reject() override {
        if (stage != Stage::Idle) {
            timer.stop();
            if (QMessageBox::question(this, "取消录制", "丢弃本次录制？",
                                      QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
                timer.start(150);
                return;
            }
        }
        clean();
        QDialog::reject();
    }

    void clean() {
        timer.stop();
        if(preview) {preview->pause();preview->seek(anchor);}
        if (audio) audio->requestInterruption();
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(5000);
        }
        audio.reset();
        work.reset();
        stage = Stage::Idle;
    }

    void fail(const QString &message) {
        const auto reason = message;
        clean();
        updateControls();
        status->setText("录制未保存");
        QMessageBox::warning(this, "无法完成录制", reason);
    }

    void begin() {
        if (stage != Stage::Idle) return;
        const bool video = mode->currentIndex() != 0;
        if (toolPath("ffmpeg").isEmpty()) return fail("找不到 FFmpeg。");
        if (!video && !mic->isChecked() && !system->isChecked()) return fail("请至少选择一种声音来源。");
        if (mode->currentIndex() == 2 && windows->currentIndex() < 0) return fail("请选择需要录制的窗口。");
        QDir home(QStandardPaths::writableLocation(video ? QStandardPaths::MoviesLocation :
                                                          QStandardPaths::MusicLocation));
        const QString suffix = video ? ".mp4" : ".wav";
        target = QFileDialog::getSaveFileName(this, "选择新文件",
            home.filePath((video ? "录屏-" : "录音-") +
                          QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + suffix),
            video ? "MP4 视频 (*.mp4)" : "WAV 音频 (*.wav)", nullptr, QFileDialog::DontConfirmOverwrite);
        if (target.isEmpty()) return;
        if (!target.endsWith(suffix, Qt::CaseInsensitive)) target += suffix;
        if (QFileInfo::exists(target)) return fail("录制仅保存为新文件，请更换文件名。");
        if(preview) return countDown();
        launch();
    }

    void countDown() {
        stage=Stage::Countdown;
        skipLead=-1.;
        origin=captureTime();
        updateControls();
        status->setText("3 秒后录制…");
        timer.start(50);
    }
    void launch() {
        const bool video=mode->currentIndex()!=0;
        const auto suffix=video?".mp4":".wav";
        work = std::make_unique<QTemporaryDir>(QFileInfo(target).dir().filePath(".record-XXXXXX"));
        if (!work->isValid()) return fail("无法在目标目录创建临时文件。");
        completed = work->filePath(QStringLiteral("recording")+suffix);
        screen.clear();
        diagnostics.clear();
        QStringList args;
        if (video) {
            QString source = "desktop";
            if (mode->currentIndex() == 2) {
                const HWND hwnd = reinterpret_cast<HWND>(quintptr(windows->currentData().toULongLong()));
                const auto title = windows->currentText();
                if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || nativeWindowTitle(hwnd) != title ||
                    FindWindowW(nullptr, title.toStdWString().c_str()) != hwnd)
                    return fail("窗口已变化、已最小化或存在重名，请刷新并重新选择。");
                source = "title=" + title;
            }
            screen = work->filePath("screen.mp4");
            args << "-hide_banner" << "-loglevel" << "error" << "-f" << "gdigrab"
                 << "-framerate" << "30" << "-draw_mouse" << (cursor->isChecked() ? "1" : "0")
                 << "-i" << source << "-an" << "-vf" << "pad=ceil(iw/2)*2:ceil(ih/2)*2"
                 << "-pix_fmt" << "yuv420p" << "-r" << "30";
            QProcess codecs;
            codecs.start(toolPath("ffmpeg"), {"-hide_banner", "-encoders"});
            if (codecs.waitForFinished(4000) && codecs.readAllStandardOutput().contains(" libx264 "))
                args << "-c:v" << "libx264" << "-preset" << "ultrafast" << "-crf" << "18";
            else
                args << "-c:v" << "mpeg4" << "-q:v" << "3";
            args << screen;
        }
        origin = captureTime();
        if (mic->isChecked() || system->isChecked()) {
            audio = std::make_unique<AudioWorker>();
            audio->folder = work->path();
            audio->mic = mic->isChecked();
            audio->system = system->isChecked();
            audio->origin = origin;
            audio->start();
        }
        if (video) process.start(toolPath("ffmpeg"), args);
        stage = Stage::Recording;
        if(preview) preview->togglePlayback();
        updateControls();
        status->setText("正在启动录制…");
        timer.start(150);
    }

    void finish() {
        if (stage != Stage::Recording) return;
        end = captureTime();
        if(preview) preview->pause();
        if (audio) audio->requestInterruption();
        if (!screen.isEmpty()) process.write("q\n");
        stage = Stage::Stopping;
        status->setText("正在保存…");
        updateControls();
    }

    void mix() {
        QStringList args{"-nostdin", "-hide_banner", "-loglevel", "error"};
        const bool video = !screen.isEmpty();
        // gdigrab starts after FFmpeg initialization. Align both audio inputs
        // to the actual recorded video duration instead of a fixed latency.
        double skip = qMax(0.,skipLead);
        if (video) {
            args << "-i" << screen;
            QProcess probe;
            probe.start(toolPath("ffprobe"), {"-v", "error", "-show_entries", "format=duration",
                        "-of", "default=nw=1:nk=1", screen});
            if (probe.waitForFinished(4000)) {
                const auto seconds = probe.readAllStandardOutput().trimmed().toDouble();
                if (seconds > 0) skip = qMax(0., double(end-origin)/second - seconds);
            }
        }
        for (const auto &s : std::as_const(audio->streams)) {
            if (skip > 0) args << "-ss" << QString::number(skip, 'f', 4);
            args << "-f" << s.format << "-ar" << QString::number(s.rate)
                 << "-ac" << QString::number(s.channels) << "-i" << s.path;
        }
        if (video) args << "-map" << "0:v:0" << "-c:v" << "copy";
        if (audio->streams.size()==2 && video && splitAudio->isChecked()) {
            args << "-map" << "1:a:0" << "-map" << "2:a:0" << "-metadata:s:a:0" << "title=Microphone"
                 << "-metadata:s:a:1" << "title=System";
        } else if (audio->streams.size() == 2) {
            const int i = video ? 1 : 0;
            args << "-filter_complex"
                 << QString("[%1:a]aformat=channel_layouts=stereo[a];"
                            "[%2:a]aformat=channel_layouts=stereo[b];"
                            "[a][b]amix=inputs=2:duration=longest:dropout_transition=0[out]").arg(i).arg(i+1)
                 << "-map" << "[out]";
        } else {
            args << "-map" << (video ? "1:a:0" : "0:a:0");
        }
        args << "-ar" << "48000" << "-ac" << "2";
        if (video) args << "-c:a" << "aac" << "-b:a" << "192k" << "-movflags" << "+faststart";
        else args << "-c:a" << "pcm_s16le" << "-rf64" << "auto";
        args << completed;
        diagnostics.clear();
        stage = Stage::Mixing;
        status->setText("正在合并录制内容…");
        process.start(toolPath("ffmpeg"), args);
    }

    void tick() {
        if(stage==Stage::Countdown) {
            const int left=3-int((captureTime()-origin)/second);
            if(left<=0) return launch();
            status->setText(QString("%1 秒后录制…").arg(left));
            return;
        }
        if (audio && audio->isFinished()) {
            audio->wait();
            if (!audio->error.isEmpty()) return fail(audio->error);
        }
        const bool processing = process.state() != QProcess::NotRunning;
        const bool video = !screen.isEmpty();
        if (stage == Stage::Recording) {
            if (video && !processing) return fail("录屏意外结束。请检查 FFmpeg 的 gdigrab 支持和目标窗口。\n"
                                                   + QString::fromUtf8(diagnostics));
            status->setText("● 正在录制    " + timeCode((captureTime()-origin)/10000));
            return;
        }
        if (stage == Stage::Stopping && captureTime()-end > 30*second)
            return fail("录制未能正常结束，请检查设备和磁盘空间。");
        if (processing || (audio && !audio->isFinished())) return;
        if ((stage == Stage::Mixing || video) &&
            (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0))
            return fail("FFmpeg 录制或合并失败。\n" + QString::fromUtf8(diagnostics));
        if (stage == Stage::Stopping && audio) {
            audio->wait();
            if (!audio->error.isEmpty()) return fail(audio->error);
            return mix();
        }
        const auto file = audio ? completed : screen;
        if (QFileInfo(file).size() < 64 || !QFile::rename(file, target))
            return fail("无法写入录制文件。请检查录制时长、目标文件名及剩余空间。");
        resultPath = target;
        clean();
        accept();
    }
};
} // namespace
#endif

QString captureMedia(QWidget *parent) {
#ifdef Q_OS_WIN
    CaptureDialog dialog(parent);
    return dialog.exec() == QDialog::Accepted ? dialog.resultPath : QString{};
#else
    QMessageBox::information(parent, "录音和录屏", "录制需要 Windows 音频和桌面捕获服务。");
    return {};
#endif
}

QString captureNarration(QWidget *parent,Preview *preview) {
#ifdef Q_OS_WIN
    CaptureDialog dialog(parent,preview);
    dialog.move(parent->mapToGlobal(QPoint(12,qMax(0,parent->height()-260))));
    return dialog.exec()==QDialog::Accepted?dialog.resultPath:QString{};
#else
    Q_UNUSED(preview);
    return captureMedia(parent);
#endif
}
