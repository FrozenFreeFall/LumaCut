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
            bool expectSuccess, bool cancel = false, const ExportOptions &options = {})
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
    job.start(project, output, ffmpeg, options);
    if (!done) loop.exec();
    check(done && !job.isRunning(), "Export timed out");
    check(success == expectSuccess, "Unexpected export result for " + output + ": " + message);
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
    auto shot = [](const Media &media, qint64 a, qint64 b, int track = 0, qint64 offset = 0) {
        Clip c;
        c.media = media;
        c.inMs = a;
        c.outMs = b;
        c.track = track;
        c.startMs = offset;
        return c;
    };
    project.clips = {shot(tone, 1000, 2000), shot(muted, 250, 750), shot(tone, 0, 500)};
    project.clips[0].speed = 2.;
    project.clips[0].volume = .5;
    project.clips[0].caption = "字幕 100%: 'A'";
    project.clips[1].speed = .5;
    project.clips[2].volume = 0.;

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

    // A timed PNG must cover only part of the canvas, and only during its span.
    const auto imagePath = dir.filePath("片 01.png");
    QImage image(160, 90, QImage::Format_ARGB32);
    image.fill(Qt::yellow);
    check(image.save(imagePath), "Cannot create PNG");
    const Media still{imagePath, 5000, 160, 90, false, MediaKind::Image};
    auto sticker = shot(still, 0, 500, 2, 500);
    sticker.scale = .5;
    project.clips = {shot(tone, 0, 2000), sticker};
    ExportOptions range;
    range.startMs = 250;
    range.endMs = 1250;
    range.width = 160;
    range.height = 90;
    range.fps = 24;
    range.videoKbps = 400;
    const auto crop = dir.filePath("crop.mov");
    render(job, ffmpeg, project, crop, true, false, range);
    auto decode = [&](const QString &path, int fps) {
        return run(ffmpeg, {"-v", "error", "-i", path, "-an", "-vf", "fps=" + QString::number(fps),
                            "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1"});
    };
    const auto png = decode(crop, 4);
    check(png.size() == 160 * 90 * 3 * 4, "Wrong range or size");
    auto greenAt = [&](int frame, int x) {
        return static_cast<uchar>(png.at(((frame * 90 + 45) * 160 + x) * 3 + 1));
    };
    check(greenAt(0, 80) < 30 && greenAt(1, 80) > 200 && greenAt(2, 80) > 200 &&
          greenAt(3, 80) < 30 && greenAt(1, 25) < 30, "Timed image overlay missing or misplaced");
    ExportOptions cover;
    cover.startMs = 750;
    const auto frame = dir.filePath("cover.png");
    render(job, ffmpeg, project, frame, true, false, cover);
    const QImage overlayFrame(frame);
    check(overlayFrame.size() == QSize(project.width, project.height) &&
          overlayFrame.pixelColor(160,90).green() > 210 && overlayFrame.pixelColor(60,90).red() > 210,
          "Cover missed an active layer");
    cover.startMs = 1999;
    render(job, ffmpeg, project, frame, true, false, cover);
    check(QImage(frame).pixelColor(160,90).blue() > 210, "Cover at the end of footage is blank");

    // A detached soundtrack may extend past V1. Muting V1 must not mute it.
    auto voice = shot(tone, 0, 500, 6, 750);
    project.clips = {shot(tone, 0, 500), voice};
    project.tracks[0].muted = true;
    const auto audioPath = dir.filePath("track.wav");
    render(job, ffmpeg, project, audioPath, true);
    const auto wav = run(ffmpeg, {"-v", "error", "-i", audioPath, "-ac", "1", "-ar", "8000",
                                 "-f", "s16le", "pipe:1"});
    check(wav.size() == 20000 && wav.left(8000).count('\0') == 8000 &&
          wav.mid(14000, 2000).count('\0') < 1500, "Misaligned or missing detached audio");
    project.tracks[0].muted = false;

    // Many clips shorter than a frame must use the cumulative frame grid,
    // also across batches and the final concat pass.
    auto quick = shot(muted, 0, 100);
    quick.speed = 4;
    project.clips = QVector<Clip>(40, quick);
    render(job, ffmpeg, project, output, true);
    const auto nb = run(ffprobe, {"-v", "error", "-select_streams", "v:0", "-show_entries",
                                 "stream=nb_frames", "-of", "default=nw=1:nk=1", output});
    check(nb.trimmed().toInt() == 30, "Sub-frame clips changed the sequence length");

    // Exercise transforms, LUT import (including a path with punctuation),
    // opacity/scale/rotation keyframes, audio processing and animated text.
    QFile lut(dir.filePath("look '01'.cube"));
    check(lut.open(QIODevice::WriteOnly), "Cannot create LUT");
    lut.write("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n");
    lut.close();
    auto fx = shot(tone, 250, 1000);
    fx.cropLeft = fx.cropBottom = .15;
    fx.flipH = fx.flipV = fx.reverse = true;
    fx.brightness = .05;
    fx.contrast = 1.1;
    fx.saturation = .9;
    fx.hue = 10;
    fx.exposure = fx.temperature = .25;
    fx.vignette = fx.blur = fx.sharpen = .4;
    fx.mosaic = 6;
    fx.lut = lut.fileName();
    fx.lutStrength = .5;
    fx.chroma = "#00ff00";
    fx.mask = "circle";
    fx.feather = .1;
    fx.denoise = fx.normalize = fx.duck = true;
    fx.fadeInMs = fx.fadeOutMs = 100;
    fx.keys = {{300, -.15, .1, .75, 12., .9, .7}, {650, .1, -.1, .9, 25., .8, .4}};
    auto text = shot({{}, 500, 0, 0, false, MediaKind::Text}, 0, 500, 3, 100);
    text.caption = "标题 • Title";
    text.animation = "fade";
    text.outline = 2;
    text.shadow = true;
    voice.startMs = 100;
    project.clips = {fx, voice, text};
    project.blurBackground = true;
    render(job, ffmpeg, project, dir.filePath("effects.mkv"), true);
    project.blurBackground = false;
    project.clips.clear();
    for (const auto &name : {"", "fade", "dissolve", "slideleft", "zoomin", "fadeblack", "fadewhite"}) {
        auto c = shot(muted, 0, 300);
        c.transition = name;
        c.transitionMs = 200;
        c.freeze = true;
        project.clips << c;
    }
    text.animation = "slide";
    project.clips << text;
    text.startMs = 900;
    text.animation = "zoom";
    project.clips << text;
    ExportOptions preview;
    preview.preview = true;
    preview.startMs = 750;
    preview.endMs = 2000;
    render(job, ffmpeg, project, dir.filePath("seek-preview.mp4"), true, false, preview);
    render(job, ffmpeg, project, dir.filePath("transitions.gif"), true);

    // Four characters over two lines. A seek into an existing caption
    // must reveal exactly the same characters as sequential playback.
    auto lyric = shot({{}, 2000, 0, 0, false, MediaKind::Text}, 0, 2000, 3, 300);
    lyric.caption = "HH\nHH";
    lyric.fontSize = 200;
    lyric.highlight = true;
    project.clips = {lyric};
    render(job, ffmpeg, project, output, true);
    const auto highlighted = decode(output, 4);
    const int frameBytes = project.width * project.height * 3;
    auto litAreas = [&](const QImage &img) {
        int areas = 0;
        for (int y = 0; y < img.height(); ++y) {
            for (int x = 0; x < img.width(); ++x) {
                const QColor p = img.pixelColor(x, y);
                if (p.red() > 150 && p.green() > 125 && p.red() - p.blue() > 80)
                    areas |= 1 << (2 * (y >= img.height() / 2) + (x >= img.width() / 2));
            }
        }
        return areas;
    };
    check(highlighted.size() >= frameBytes * 8, "Short highlighted subtitle clip");
    for (int i = 0; i < 4; ++i) {
        const int index = 1 + i * 2; // .375, .875, 1.375, 1.875 seconds
        const QImage view(reinterpret_cast<const uchar *>(highlighted.constData() + index * frameBytes),
                          project.width, project.height, QImage::Format_RGB888);
        const auto mask = litAreas(view);
        check(mask == (2 << i) - 1, QString("Wrong highlighted letters at step %1: %2").arg(i).arg(mask));
    }
    cover.startMs = 1375;
    render(job, ffmpeg, project, frame, true, false, cover);
    check(litAreas(QImage(frame)) == 7, "Seeking reset subtitle highlighting");
    project.clips[0].caption = "H H";
    cover.startMs = 1150;
    render(job, ffmpeg, project, frame, true, false, cover);
    const auto oneLine = litAreas(QImage(frame));
    check((oneLine & 5) && !(oneLine & 10), "Single-line highlight counted whitespace or leaked");
    project.clips[0].caption = "H";
    render(job, ffmpeg, project, frame, true, false, cover);
    check(litAreas(QImage(frame)) != 0, "Single character highlight is missing");

    // Transparent MOV and PNG sequence preserve alpha, including the empty lead-in.
    ExportOptions transparent;
    transparent.alpha=true;
    transparent.startMs=0; transparent.endMs=500;
    const auto mov=dir.filePath("alpha.mov");
    render(job,ffmpeg,project,mov,true,false,transparent);
    const auto pix=run(ffprobe,{"-v","error","-select_streams","v:0","-show_entries","stream=pix_fmt","-of","csv=p=0",mov});
    check(pix.contains("argb"),"MOV lost its alpha channel");
    const auto frames=dir.filePath("alpha.png");
    transparent.sequence=true;
    render(job,ffmpeg,project,frames,true,false,transparent);
    QImage firstImage(frames+"/frame-00000001.png");
    check(!firstImage.isNull() && firstImage.pixelColor(0,0).alpha()==0,"PNG sequence alpha missing");
    check(QDir(frames).entryList({"*.png"},QDir::Files).size()==qRound(project.fps*.5),"Incorrect PNG sequence count");
    ExportOptions subtitles;
    subtitles.title="LumaCut test";
    subtitles.author="Author";
    subtitles.subtitles=ExportOptions::External;
    subtitles.startMs=500; subtitles.endMs=1250;
    subtitles.inspect=true;
    render(job,ffmpeg,project,dir.filePath("external.mp4"),true,false,subtitles);
    QString parseError;
    QVector<Clip> cues;
    check(readSrt(dir.filePath("external.srt"),cues,parseError) && cues.size()==1 &&
        cues.first().startMs==0 && cues.first().duration()==750,"Sidecar range mismatch");
    subtitles.subtitles=ExportOptions::Embed;
    subtitles.cover=frame;
    const auto embedded=dir.filePath("embedded.mp4");
    render(job,ffmpeg,project,embedded,true,false,subtitles);
    const auto info=run(ffprobe,{"-v","error","-show_streams","-show_format","-of","json",embedded});
    check(info.contains("mov_text") && info.contains("LumaCut test") && info.contains("png"),"Embedded subtitle or cover missing");

    // Optional software codecs depend on the user's FFmpeg build.
    project.clips = {shot(tone, 0, 250)};
    project.width = 160;
    project.height = 90;
    const auto encoders = run(ffmpeg, {"-hide_banner", "-encoders"});
    auto optional = [&](const QString &ext, const QString &encoder, const QByteArray &required) {
        if (!encoders.contains(" " + required + " ")) return;
        ExportOptions options;
        options.encoder = encoder;
        render(job, ffmpeg, project, dir.filePath(encoder + "." + ext), true, false, options);
    };
    optional("mp4", "libx265", "libx265");
    optional("mp4", "libaom-av1", "libaom-av1");
    if (encoders.contains(" libopus ")) optional("webm", "libvpx-vp9", "libvpx-vp9");
    optional("mp3", "libx264", "libmp3lame");
    optional("m4a", "libx264", "aac");
    optional("flac", "libx264", "flac");
    // If no NVIDIA encoder can start, the same request must still yield a
    // playable H.264 file by falling back to x264.
    ExportOptions gpu;
    gpu.encoder = "h264_nvenc";
    render(job, ffmpeg, project, output, true, false, gpu);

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
