#include "Preview.h"

#include <QApplication>
#include <QDebug>
#include <QEventLoop>
#include <QMediaPlayer>
#include <QPixmap>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

int main(int argc, char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
    if (ffmpeg.isEmpty()) {
        qWarning() << "Skipping preview test because ffmpeg is missing from PATH";
        return 77;
    }
    QTemporaryDir dir;
    if (!dir.isValid()) return 1;
    const auto first = dir.filePath("red blue.mp4");
    const auto last = dir.filePath("green.mp4");
    // Intra-only silent video makes seeks deterministic without requiring a sound card.
    QProcess make;
    make.start(ffmpeg, {"-v", "error", "-nostdin",
                        "-f", "lavfi", "-i", "color=red:size=160x90:rate=25:d=1",
                        "-f", "lavfi", "-i", "color=blue:size=160x90:rate=25:d=1",
                        "-f", "lavfi", "-i", "color=lime:size=160x90:rate=25:d=1",
                        "-filter_complex", "[0:v][1:v]concat=n=2:v=1:a=0[rb]",
                        "-map", "[rb]", "-an", "-c:v", "mpeg4", "-g", "1", first,
                        "-map", "2:v", "-an", "-c:v", "mpeg4", "-g", "1", last});
    if (!make.waitForFinished(15000) || make.exitStatus() != QProcess::NormalExit || make.exitCode()) {
        qCritical() << "Unable to generate preview fixtures" << make.errorString()
                    << make.readAllStandardError();
        return 1;
    }
    const Media rb{first, 2000, 160, 90, false};
    const Media green{last, 1000, 160, 90, false};
    Project project;
    project.width = 320;
    project.height = 180;
    project.fps = 25;
    project.library = {rb, green};
    project.clips = {{rb, 200, 1000, 1.0, 1.0, {}},
                     {rb, 1000, 1800, 1.25, 0.5, "Second"},
                     {green, 100, 800, 1.0, 0.0, {}}};

    QString error;
    bool track = false, split = false, switched = false, backwards = false;
    qint64 previous = 0;
    Preview preview;
    preview.setAttribute(Qt::WA_DontShowOnScreen);
    preview.resize(320, 180);
    preview.show();
    auto *player = preview.findChild<QMediaPlayer *>();
    if (!player) return 1;
    QObject::connect(&preview, &Preview::errorOccurred, &app,
                     [&](const QString &message) { error = message; });
    QObject::connect(&preview, &Preview::positionChanged, &app, [&](qint64 ms) {
        if (!track) return;
        split |= ms == project.startOf(1);
        switched |= ms == project.startOf(2);
        backwards |= ms < previous;
        previous = ms;
    });
    // Sample the composited widget, so a moving cursor over a blank view fails.
    auto color = [&] {
        const QImage image = preview.grab().toImage();
        return image.pixelColor(image.width() / 2, image.height() / 2);
    };
    auto waitFor = [&](const char *stage, auto condition) {
        QEventLoop loop;
        QTimer poll;
        bool reached = false;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            reached = condition();
            if (reached || !error.isEmpty()) loop.quit();
        });
        poll.start(25);
        QTimer::singleShot(7000, &loop, &QEventLoop::quit);
        loop.exec();
        if (reached && error.isEmpty()) return true;
        qCritical() << stage << "timeline" << preview.position() << "source" << player->position()
                    << player->source() << player->mediaStatus() << "pixel" << color() << error;
        return false;
    };

    preview.setProject(project, 0);
    if (!waitFor("first frame", [&] { return color().red() > 200; })) return 1;
    preview.seek(1500);
    preview.seek(1060); // 1000 + (1060 - 800) * 1.25 = 1325 ms in the first file.
    if (!waitFor("paused seek", [&] {
        return !preview.isPlaying() && preview.position() == 1060 &&
               qAbs(player->position() - 1325) < 100 && color().blue() > 200;
    })) return 1;
    preview.seek(0);
    if (!waitFor("rewind", [&] { return color().red() > 200; })) return 1;
    track = true;
    preview.togglePlayback();
    bool sawBlue = false, sawGreen = false;
    if (!waitFor("play to end", [&] {
        const QColor pixel = color();
        sawBlue |= split && pixel.blue() > 200;
        sawGreen |= switched && pixel.green() > 200;
        return !preview.isPlaying() && preview.position() == project.duration() && sawGreen;
    })) return 1;
    track = false;
    if (!split || !switched || backwards || !sawBlue) {
        qCritical() << "Invalid playback sequence" << split << switched << backwards << sawBlue;
        return 1;
    }
    preview.togglePlayback();
    if (!waitFor("restart after end", [&] {
        return preview.isPlaying() && preview.position() > 0 &&
               preview.position() < project.startOf(1) && color().red() > 200;
    })) return 1;
    preview.pause();
    if (preview.isPlaying()) return 1;
    preview.setProject(Project{}, 500);
    preview.togglePlayback();
    return preview.position() == 0 && !preview.isPlaying() ? 0 : 1;
}
