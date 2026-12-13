#include "Exporter.h"
#include <QDebug>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTimer>
#include <QtEndian>
#include <stdexcept>

namespace {
void check(bool condition, const QString &what)
{
    if (!condition) throw std::runtime_error(what.toStdString());
}

QByteArray run(const QString &program, QStringList args)
{
    QProcess process;
    if (QFileInfo(program).baseName().compare("ffmpeg", Qt::CaseInsensitive) == 0)
        args.prepend("-nostdin");
    process.start(program, args);
    process.closeWriteChannel();
    if (!process.waitForFinished(90000) || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        throw std::runtime_error((program + "\n" + process.errorString() + "\n"
                                  + QString::fromUtf8(process.readAllStandardError())).toStdString());
    return process.readAllStandardOutput();
}

void render(Exporter &job, const QString &ffmpeg, const Project &project, const QString &output,
            bool expectSuccess, bool cancel = false)
{
    QEventLoop loop;
    bool done = false;
    bool success = false;
    QString message;
    int percent = -1;
    QObject::connect(&job, &Exporter::progress, &loop, [&](int value) {
        percent = value;
        if (cancel && value == 0) QTimer::singleShot(0, &loop, [&job] { job.cancel(); });
    });
    QObject::connect(&job, &Exporter::finished, &loop, [&](bool ok, const QString &text) {
        done = true;
        success = ok;
        message = text;
        loop.quit();
    });
    QTimer::singleShot(120000, &loop, &QEventLoop::quit);
    job.start(project, output, ffmpeg, "libx264");
    if (!done) loop.exec();
    check(done && !job.isRunning(), "Export timed out");
    check(success == expectSuccess, "Unexpected export result: " + message);
    if (success) check(percent == 100, "Export did not report completion");
}

void test(const QString &ffmpeg, const QString &ffprobe)
{
    QTemporaryDir dir;
    check(dir.isValid(), "No temporary directory");
    const auto source = dir.filePath("红 蓝 'source'.mp4");
    const auto silent = dir.filePath("绿.mp4");
    const auto output = dir.filePath("成片 01.mp4");
    run(ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "color=red:size=160x120:rate=30:d=1",
                 "-f", "lavfi", "-i", "color=blue:size=160x120:rate=30:d=1",
                 "-f", "lavfi", "-i", "sine=frequency=800:duration=2",
                 "-filter_complex", "[0:v][1:v]concat=n=2:v=1:a=0[v]", "-map", "[v]", "-map", "2:a",
                 "-c:v", "libx264", "-c:a", "aac", source});
    run(ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "color=green:size=320x180:rate=25:d=1",
                 "-c:v", "libx264", silent});
    const Media tone{source, 2000, 160, 120, true};
    const Media muted{silent, 1000, 320, 180, false};
    Project project;
    project.width = 320;
    project.height = 180;
    project.fps = 30;
    project.library = {tone, muted};
    project.clips = {{tone, 1000, 2000, 2.0, 0.5, "字幕 100%: 'A'"},
                     {muted, 250, 750, 0.5, 1.0, {}},
                     {tone, 0, 500, 1.0, 0.0, {}}};

    Exporter job;
    QFile file(output);
    check(file.open(QIODevice::WriteOnly) && file.write("original") == 8, "Cannot seed output");
    file.close();
    render(job, ffmpeg, project, source, false);
    render(job, ffmpeg, project, output, false, true);
    render(job, dir.filePath("no-such-ffmpeg"), project, output, false);
    check(file.open(QIODevice::ReadOnly) && file.readAll() == "original", "Failure overwrote output");
    file.close();
    render(job, ffmpeg, project, output, true);

    const auto probe = run(ffprobe, {"-v", "error", "-show_streams", "-of", "json", output});
    const auto streams = QJsonDocument::fromJson(probe).object()["streams"].toArray();
    check(streams.size() == 2, "Expected one audio and one video stream");
    const auto video = streams.at(0).toObject();
    const auto audio = streams.at(1).toObject();
    check(video["codec_name"].toString() == "h264" && video["width"].toInt() == 320 &&
          video["height"].toInt() == 180 && video["nb_frames"].toString().toInt() == 60 &&
          qAbs(video["duration"].toString().toDouble() - 2.0) < 0.04, "Video format or duration mismatch");
    check(audio["codec_name"].toString() == "aac" && audio["sample_rate"].toString() == "48000" &&
          audio["channels"].toInt() == 2 && qAbs(audio["duration"].toString().toDouble() - 2.0) < 0.05,
          "Audio format or duration mismatch");

    // Sample the actual render at 0.25, 0.75, 1.25, 1.75 seconds.
    const auto rgb = run(ffmpeg, {"-v", "error", "-i", output, "-an", "-vf", "fps=2", "-pix_fmt", "rgb24",
                                 "-f", "rawvideo", "pipe:1"});
    check(rgb.size() == 320 * 180 * 3 * 4, "Unexpected decoded video length");
    auto pixel = [&](int frame, int x, int y, int channel) {
        return static_cast<uchar>(rgb.at(((frame * 180 + y) * 320 + x) * 3 + channel));
    };
    check(pixel(0, 160, 90, 2) > 210 && pixel(1, 160, 90, 1) > 90 &&
          pixel(2, 160, 90, 1) > 90 && pixel(3, 160, 90, 0) > 210, "Wrong clip order, trim or speed");
    check(pixel(0, 5, 90, 2) < 10, "Missing letterbox");
    int titlePixels = 0;
    for (int y = 125; y < 175; ++y)
        for (int x = 50; x < 270; ++x)
            if (pixel(0, x, y, 0) > 140 && pixel(0, x, y, 1) > 140) ++titlePixels;
    check(titlePixels > 5, "Missing caption");

    const auto pcm = run(ffmpeg, {"-v", "error", "-i", output, "-vn", "-ac", "1", "-ar", "8000",
                                 "-f", "s16le", "pipe:1"});
    check(pcm.size() >= 31000, "Audio stream ended early");
    auto peak = [&](int start) {
        int value = 0;
        for (int i = start; i < start + 1500; ++i)
            value = qMax(value, qAbs(int(qFromLittleEndian<qint16>(pcm.constData() + i * 2))));
        return value;
    };
    check(peak(1000) > 700 && peak(1000) < 3000, "Volume or tone mismatch");
    check(peak(5000) < 10 && peak(13000) < 10, "Silent or muted segment contains audio");

    project.clips.resize(1);
    render(job, ffmpeg, project, output, true);
    const auto duration = run(ffprobe, {"-v", "error", "-show_entries", "format=duration", "-of",
                                        "default=nw=1:nk=1", output});
    check(qAbs(duration.trimmed().toDouble() - 0.5) < 0.05, "Single-clip duration mismatch");
}
} // namespace

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    try {
        const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
        const auto ffprobe = QStandardPaths::findExecutable("ffprobe");
        if (ffmpeg.isEmpty() || ffprobe.isEmpty() ||
            !run(ffmpeg, {"-hide_banner", "-encoders"}).contains(" libx264 ")) {
            qWarning() << "Skipped: PATH must include FFmpeg with libx264 and FFprobe.";
            return 77;
        }
        test(ffmpeg, ffprobe);
        return 0;
    } catch (const std::exception &error) {
        qCritical().noquote() << error.what();
        return 1;
    }
}
