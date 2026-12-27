#include "MediaReader.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <algorithm>

#define CHECK(expr) do { if (!(expr)) { qCritical() << __LINE__ << #expr; return 1; } } while (0)

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const auto ffmpeg = toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    QTemporaryDir folder;
    CHECK(folder.isValid());
    qputenv("LUMACUT_CACHE_DIR", folder.filePath("cache").toLocal8Bit());
    const auto source = folder.filePath("分镜 1.mp4");
    const auto audio = folder.filePath("配音.wav");
    const auto gif = folder.filePath("动画.gif");
    const auto image = folder.filePath("封面.png");
    auto make = [&](QStringList args) {
        args.prepend("error");
        args.prepend("-v");
        args.prepend("-nostdin");
        return QProcess::execute(ffmpeg, args) == 0;
    };
    CHECK(make({"-f", "lavfi", "-i", "color=red:s=320x180:r=25:d=1",
                "-f", "lavfi", "-i", "color=blue:s=320x180:r=25:d=1",
                "-f", "lavfi", "-i", "sine=f=500:d=2",
                "-filter_complex", "[0:v][1:v]concat=n=2:v=1:a=0[v]",
                "-map", "[v]", "-map", "2:a", "-c:v", "mpeg4", "-c:a", "aac", source}));
    CHECK(make({"-i", source, "-vn", audio, "-an", "-vf", "fps=5", gif}));
    CHECK(make({"-i", source, "-frames:v", "1", image}));
    const auto v = readMedia(source);
    CHECK(v.error.isEmpty() && v.media.kind == MediaKind::Video && v.media.hasAudio);
    CHECK(v.poster.size() == QSize(240, 136) && v.media.durationMs == 2000);
    CHECK(v.media.audioStreams==1);
    const auto multi=folder.filePath("two.mp4");
    CHECK(make({"-i",source,"-map","0:v","-map","0:a","-map","0:a","-c","copy",multi}));
    const auto both=readMedia(multi);
    CHECK(both.media.audioStreams==2);
    QString proxyError;
    const auto twoProxy=createProxy(both.media,2,proxyError);
    CHECK(!twoProxy.isEmpty() && readMedia(twoProxy).media.audioStreams==2);
    const auto a = readMedia(audio);
    CHECK(a.error.isEmpty() && a.media.kind == MediaKind::Audio && a.media.hasAudio);
    CHECK(a.media.width == 0 && a.media.height == 0);
    const auto g = readMedia(gif);
    CHECK(g.error.isEmpty() && g.media.kind == MediaKind::Gif && g.media.durationMs > 1000);
    const auto p = readMedia(image);
    CHECK(p.error.isEmpty() && p.media.kind == MediaKind::Image && p.media.durationMs == 5000);
    CHECK(analyzeMedia(p.media).frames.size() == 1);
    const auto strip = analyzeMedia(v.media);
    CHECK(strip.frames.size() >= 2 && strip.samples.size() == 200);
    CHECK(strip.frames.first().pixelColor(80,45).red() > 180);
    CHECK(strip.frames.last().pixelColor(80,45).blue() > 180);
    CHECK(*std::max_element(strip.samples.cbegin(), strip.samples.cend()) > .05f);
    CHECK(analyzeMedia(a.media).samples.size() >= 190);
    const auto cached = analyzeMedia(v.media);
    CHECK(cached.frames.size() == strip.frames.size() && cached.samples.size() == strip.samples.size());
    CHECK(qAbs(cached.samples[5]-strip.samples[5]) < .001f);
    CHECK(analyzeMedia(v.media, [] { return true; }).frames.isEmpty());
    QString error;
    CHECK(createProxy(v.media, 4, error, [] { return true; }).isEmpty() && !error.isEmpty());
    CHECK(createProxy(v.media, 3, error).isEmpty());
    const auto proxy = createProxy(v.media, 2, error);
    if (!error.isEmpty()) qCritical() << error;
    CHECK(error.isEmpty() && !proxy.isEmpty() && proxyPath(v.media, 2) == proxy);
    const auto half = readMedia(proxy);
    CHECK(half.error.isEmpty() && half.media.hasAudio && half.media.width == 160 && half.media.height == 90);
    CHECK(createProxy(v.media, 2, error) == proxy);
    QFile modified(source);
    CHECK(modified.open(QIODevice::Append) && modified.write("!",1)==1);
    modified.close();
    CHECK(proxyPath(v.media, 2).isEmpty());
    CHECK(!readMedia(folder.filePath("missing.mp4")).error.isEmpty());

    const auto untouched=QFileInfo(twoProxy).absolutePath()+"/my-video.mp4";
    CHECK(QFile::copy(twoProxy,untouched));
    CHECK(maintainMediaCache().files>1);
    CHECK(maintainMediaCache(0,true,{twoProxy}).failed==0 && QFileInfo::exists(twoProxy));
    CHECK(maintainMediaCache(0).removed>0 && QFileInfo::exists(untouched) && !QFileInfo::exists(twoProxy));
    return 0;
}
