#include "Capture.h"
#include "ExportDialog.h"
#include "Exporter.h"
#include "MediaReader.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDebug>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QtEndian>

#define CHECK(expr) do { if (!(expr)) { qCritical() << __LINE__ << #expr; return 1; } } while (0)

int main(int argc, char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir folder;
    CHECK(folder.isValid());
    qputenv("LUMACUT_CACHE_DIR", folder.filePath("cache").toLocal8Bit());
    const auto ffmpeg = toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    QProcess codecs;
    codecs.start(ffmpeg, {"-hide_banner", "-encoders"});
    if (!codecs.waitForFinished(6000) || !codecs.readAllStandardOutput().contains(" libx264 ")) return 77;

#ifdef Q_OS_WIN
    // Exercise only startup and cancellation. Do not record any user devices.
    bool recordingDialogOpened = false;
    QTimer::singleShot(0,&app,[&]{
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
            recordingDialogOpened = true;
            dialog->reject();
        }
    });
    CHECK(captureMedia(nullptr).isEmpty() && recordingDialogOpened);
#endif

    const auto source = folder.filePath("原片.mp4");
    CHECK(QProcess::execute(ffmpeg, {"-nostdin", "-v", "error", "-f", "lavfi", "-i",
          "color=blue:size=160x90:rate=25:d=1", "-f", "lavfi", "-i", "sine=f=300:d=1",
          "-c:v", "libx264", "-c:a", "aac", source}) == 0);
    const auto result = readMedia(source);
    CHECK(result.error.isEmpty());
    Project p;
    p.library.append(result.media);
    p.width = 160;
    p.height = 90;
    p.fps = 25;
    Clip c;
    c.media = result.media;
    c.outMs = 500;
    p.clips.append(c);
    // V1 plays in the first half, A1 in the second. The mixer only monitors
    // V1, but a stem export must still include A1, isolated and in sync.
    Clip audio;
    audio.media = result.media;
    audio.track = 5;
    audio.startMs = 500;
    audio.outMs = 500;
    p.clips.append(audio);
    p.tracks[0].fx.insert("solo", true);
    p.tracks[5].muted = true;
    // The first segment has no dialogue. Only the second gets subtitles.
    p.markers={500};
    Clip cue;
    cue.media={"",604800000,0,0,false,MediaKind::Text};
    cue.track=3;cue.startMs=500;cue.outMs=450;cue.caption="第二段";
    p.clips.append(cue);

    ExportOptions current;
    current.width=1920;current.height=1080;current.fps=30;current.startMs=500;current.endMs=750;
    Project vertical=p;
    vertical.width=1080;vertical.height=1920;vertical.fps=60;
    const auto inherited=batchOptions(vertical,current,true);
    CHECK(inherited.width==1080 && inherited.height==1920 && inherited.fps==60);
    CHECK(inherited.startMs==0 && inherited.endMs==1000);
    const auto forced=batchOptions(vertical,current,false);
    CHECK(forced.width==1920 && forced.height==1080 && forced.fps==30);
    // The first name exists on disk, then a second collision occurs in the queue.
    QFile previous(folder.filePath("项目.mp4"));
    CHECK(previous.open(QIODevice::WriteOnly) && previous.write("keep") == 4);
    previous.close();
    QElapsedTimer deadline;
    deadline.start();
    QTimer poll;
    bool started = false, completed = false;
    QObject::connect(&poll, &QTimer::timeout, &app, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *stop = dialog->findChild<QPushButton *>("cancelQueue");
        auto *list = dialog->findChild<QListWidget *>("exportQueue");
        auto *format = dialog->findChild<QComboBox *>("exportFormat");
        auto *encoder = dialog->findChild<QComboBox *>("exportEncoder");
        auto *path = dialog->findChild<QLineEdit *>("exportFolder");
        auto *name = dialog->findChild<QLineEdit *>("exportName");
        auto *add = dialog->findChild<QPushButton *>("enqueue");
        auto *stems = dialog->findChild<QAction *>("enqueueAudioTracks");
        auto *segments = dialog->findChild<QAction *>("enqueueMarkers");
        auto *subs = dialog->findChild<QComboBox *>("subtitleMode");
        auto *run = dialog->findChild<QPushButton *>("accent");
        if (deadline.elapsed() > 90000 || !stop || !list || !format || !encoder || !path || !name || !add || !stems || !segments || !subs || !run) {
            dialog->accept();
            return;
        }
        if (!started) {
            const int cpu = encoder->findData("libx264");
            if (cpu < 0) return; // hardware detection completes asynchronously
            encoder->setCurrentIndex(cpu);
            path->setText(folder.path());
            name->setText("项目");
            add->click();
            add->click();
            for (auto mode : {ExportOptions::External, ExportOptions::Embed}) {
                name->setText(mode==ExportOptions::External ? "外挂" : "内封");
                subs->setCurrentIndex(int(mode));
                segments->trigger();
            }
            name->setText("项目");
            format->setCurrentIndex(format->findData("wav"));
            stems->trigger();
            add->click();
            if (list->count() != 9 || !run->isEnabled()) {
                dialog->accept();
                return;
            }
            started = true;
            run->click();
            auto *pause=dialog->findChild<QPushButton *>("pauseExport");
            if(pause && pause->isEnabled()) {
                pause->click();
                QTimer::singleShot(100,pause,&QPushButton::click);
            }
            return;
        }
        if (stop->isEnabled()) return;
        for (int i=0; i<list->count(); ++i) qInfo() << list->item(i)->toolTip();
        completed = true;
        dialog->accept();
    });
    poll.start(75);
    exportMovies(nullptr,p,{});
    poll.stop();
    CHECK(started && completed);
    CHECK(previous.open(QIODevice::ReadOnly) && previous.readAll() == "keep");
    previous.close();
    for (const auto *file : {"外挂-001.mp4", "外挂-002.mp4", "内封-001.mp4", "内封-002.mp4"}) {
        const auto part = readMedia(folder.filePath(file));
        CHECK(part.error.isEmpty() && qAbs(part.media.durationMs-500)<75);
    }
    CHECK(!QFileInfo::exists(folder.filePath("外挂-001.srt")));
    QVector<Clip> captions;
    QString error;
    CHECK(readSrt(folder.filePath("外挂-002.srt"),captions,error));
    CHECK(captions.size()==1 && captions.first().caption==cue.caption && captions.first().startMs==0);
    CHECK(!QFileInfo::exists(folder.filePath("内封-002.srt")));
    for (const auto &file : QStringList{"内封-001.mp4","内封-002.mp4"}) {
        QProcess probe;
        probe.start(toolPath("ffprobe"),{"-v","error","-select_streams","s","-show_entries",
                     "stream=codec_name","-of","csv=p=0",folder.filePath(file)});
        CHECK(probe.waitForFinished(10000) && probe.exitCode()==0);
        CHECK(probe.readAllStandardOutput().contains("mov_text")==file.endsWith("002.mp4"));
    }
    for (const auto *file : {"项目 (1).mp4", "项目 (2).mp4", "项目.wav"}) {
        const auto out = readMedia(folder.filePath(file));
        CHECK(out.error.isEmpty() && out.media.hasAudio && qAbs(out.media.durationMs - 1000) < 75);
        CHECK(out.media.kind == (out.media.path.endsWith(".wav") ? MediaKind::Audio : MediaKind::Video));
    }
    for (const auto &file : QStringList{"项目-track-1.wav", "项目-track-6.wav", "项目.wav"}) {
        QProcess decoder;
        decoder.start(ffmpeg, {"-nostdin", "-v", "error", "-i", folder.filePath(file),
                               "-ac", "1", "-ar", "8000", "-f", "s16le", "pipe:1"});
        CHECK(decoder.waitForFinished(10000) && decoder.exitCode() == 0);
        const auto pcm = decoder.readAllStandardOutput();
        CHECK(pcm.size() == 8000 * 2);
        auto peak = [&](int first) {
            int maximum = 0;
            for (int i = first; i < first + 1600; ++i)
                maximum = qMax(maximum, qAbs(int(qFromLittleEndian<qint16>(pcm.constData() + i * 2))));
            return maximum;
        };
        const bool secondTrack = file == "项目-track-6.wav";
        CHECK(peak(secondTrack ? 5000 : 1000) > 700);
        CHECK(peak(secondTrack ? 1000 : 5000) < 10);
    }
    return 0;
}
