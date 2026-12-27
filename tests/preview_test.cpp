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
    auto shot = [](const Media &media, qint64 startMs, qint64 endMs) {
        Clip clip;
        clip.media = media;
        clip.inMs = startMs;
        clip.outMs = endMs;
        return clip;
    };
    project.clips = {shot(rb, 200, 1000), shot(rb, 1000, 1800), shot(green, 100, 800)};
    project.clips[1].speed = 1.25;
    project.clips[1].volume = .5;
    project.clips[1].caption = "Second";
    project.clips[2].volume = 0;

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

    make.start(ffmpeg, {"-hide_banner", "-encoders"});
    if (!make.waitForFinished(5000) || !make.readAllStandardOutput().contains(" libx264 ")) {
        qWarning() << "Skipping multi-track preview because libx264 is missing";
        return 77;
    }
    // The green inset crosses the five-second renderer boundary, where V1
    // switches from red to blue. Check the inset AND the underlying layer.
    const auto base = shot(rb, 0, 2000);
    auto inset = shot(green, 0, 800);
    inset.track = 1;
    inset.startMs = 4600;
    inset.scale = .5;
    project.clips = {base, base, base, inset};
    project.loop = true;
    project.rangeIn = 4650;
    project.rangeOut = 5550;
    auto border = [&] {
        const QImage image = preview.grab().toImage();
        return image.pixelColor(image.width() / 8, image.height() / 2);
    };
    // Cross-file playback can swap the active and preloaded players.
    for (auto *candidate : preview.findChildren<QMediaPlayer *>())
        if (candidate->videoOutput()) player=candidate;
    if (!player->videoOutput()) return 1;
    preview.setProject(project, 4800, 2);
    if (!waitFor("composited inset before window boundary", [&] {
        return color().green() > 200 && border().red() > 200 &&
               qAbs(player->position() - 4800) < 100;
    })) return 1;
    const auto firstWindow = player->source();
    preview.seek(5200);
    if (!waitFor("composited inset after window boundary", [&] {
        return color().green() > 200 && border().blue() > 200 &&
               player->source() != firstWindow && qAbs(player->position() - 200) < 100;
    })) return 1;
    preview.seek(5800);
    if (!waitFor("end of timed inset", [&] {
        return color().blue() > 200 && border().blue() > 200 && preview.position() == 5800;
    })) return 1;
    // Start from outside the loop and require two complete wraps. Cached
    // windows must play again with the local decoder clock reset on each lap.
    int wraps = 0;
    bool crossed = false, outside = false;
    const auto watch = QObject::connect(&preview, &Preview::positionChanged, &app, [&](qint64 ms) {
        if (ms < project.rangeIn || ms >= project.rangeOut) outside = true;
        if (ms >= 5100) crossed = true;
        if (crossed && ms == project.rangeIn) {
            ++wraps;
            crossed = false;
        }
    });
    preview.togglePlayback();
    if (!waitFor("multi-track loop across render windows", [&] {
        return wraps >= 2 && preview.isPlaying() && player->source() == firstWindow &&
               color().green() > 200 && border().red() > 200;
    })) return 1;
    QObject::disconnect(watch);
    preview.pause();
    if (outside) {
        qCritical() << "Playback escaped the selected loop range";
        return 1;
    }
    // A caption outside the current render window must not replace its file.
    Clip later;
    later.media={"",604800000,0,0,false,MediaKind::Text};
    later.track=3;later.startMs=5600;later.outMs=300;later.caption="局部更新";
    project.clips.append(later);
    preview.setProject(project,4800,2);
    if (!waitFor("local edits keep the first window",[&]{
        return player->source()==firstWindow && color().green()>200;
    })) return 1;
    project.clips.removeLast();
    // A revision affecting the current window must discard that composite.
    project.tracks[1].hidden = true;
    preview.setProject(project, 4800, 2);
    if (!waitFor("hidden track invalidates composite", [&] {
        return color().red() > 200 && border().red() > 200 && player->source() != firstWindow;
    })) return 1;
    preview.setProject(Project{}, 500);
    preview.togglePlayback();
    return preview.position() == 0 && !preview.isPlaying() ? 0 : 1;
}
