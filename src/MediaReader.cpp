#include "MediaReader.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QSettings>
#include <QRegularExpression>
#include <algorithm>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtEndian>

QString mediaCacheRoot() {
    const auto overridePath=qEnvironmentVariable("LUMACUT_CACHE_DIR");
    if (!overridePath.isEmpty()) return QDir::cleanPath(overridePath);
    auto path=QSettings().value("cacheRoot").toString();
    return path.isEmpty()?QStandardPaths::writableLocation(QStandardPaths::CacheLocation):path;
}
CacheInfo maintainMediaCache(qint64 limit,bool proxiesOnly,const QSet<QString> &keep) {
    CacheInfo info;
    const auto root=mediaCacheRoot();
    if (root.isEmpty()) return info;
    const QDir base(QDir(root).filePath("media-v1"));
    if (!base.exists() || QFileInfo(base.path()).isSymLink() || QFileInfo(base.path()).isJunction()) return info;
    const QRegularExpression hex("^[a-f0-9]{2}$");
    const QRegularExpression artifact("^[a-f0-9]{64}[.](peaks|poster[.]png|strip[.]png|(multi[.])?x[248][.]mp4)$");
    QFileInfoList files;
    for (const auto &folder:base.entryInfoList(QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks)) {
        if (!hex.match(folder.fileName()).hasMatch() || folder.isJunction() || folder.isSymLink()) continue;
        for (const auto &f:QDir(folder.filePath()).entryInfoList(QDir::Files|QDir::NoSymLinks)) {
            if (!artifact.match(f.fileName()).hasMatch() || !f.fileName().startsWith(folder.fileName())) continue;
            const bool proxy=f.suffix()=="mp4";
            if (!proxy && proxiesOnly) continue;
            info.size+=f.size();++info.files;
            if (proxy) ++info.proxies;
            if (limit>=0 && !keep.contains(f.absoluteFilePath())) files.append(f);
        }
    }
    if (limit<0 || info.size<=limit) return info;
    std::sort(files.begin(),files.end(),[](const auto &a,const auto &b){return a.lastModified()<b.lastModified();});
    for (const auto &f:files) {
        if (info.size<=limit && limit>0) break;
        if (QFile::remove(f.absoluteFilePath())) { ++info.removed;info.size-=f.size(); }
        else ++info.failed;
    }
    return info;
}

QString toolPath(const QString &name) {
    const QString root = QCoreApplication::applicationDirPath();
    const QString local = QStandardPaths::findExecutable(name, {root, root + "/tools"});
    return local.isEmpty() ? QStandardPaths::findExecutable(name) : local;
}

namespace {
constexpr int thumbWidth = 160, thumbHeight = 90, maxFrames = 48;
constexpr int waveformRate = 8000;
using Consumer = std::function<void(const QByteArray &)>;

bool stopped(const MediaCancelled &cancelled) {
    return cancelled && cancelled();
}

// Drain the pipe incrementally. In particular, never retain an entire source's PCM.
QByteArray execute(const QString &tool, const QStringList &args, QString &error,
                   const MediaCancelled &cancelled = {}, const Consumer &consume = {},
                   int timeoutMs = 20000) {
    error.clear();
    const QString exe = toolPath(tool);
    if (exe.isEmpty()) {
        error = QString("缺少 %1.exe，请将它放在程序目录或加入 PATH。").arg(tool);
        return {};
    }
    if (stopped(cancelled)) { error = "任务已取消。"; return {}; }
    QProcess process;
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(exe, args);
    if (!process.waitForStarted(5000)) {
        error = process.errorString();
        return {};
    }
    QElapsedTimer idle;
    idle.start();
    QByteArray output, diagnostic;
    do {
        process.waitForReadyRead(150);
        const auto bytes = process.readAllStandardOutput();
        diagnostic = (diagnostic + process.readAllStandardError()).right(2048);
        if (!bytes.isEmpty()) {
            idle.restart();
            if (consume) consume(bytes);
            else output += bytes;
        }
        if (stopped(cancelled)) error = "任务已取消。";
        else if (idle.elapsed() > timeoutMs) error = "读取素材超时。";
        else if (output.size() > 8 * 1024 * 1024) error = "素材信息过大。";
        if (!error.isEmpty()) {
            process.kill();
            process.waitForFinished(2000);
            return {};
        }
    } while (process.state() != QProcess::NotRunning);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        error = QString::fromUtf8(diagnostic).trimmed().left(400);
        if (error.isEmpty()) error = "无法读取文件。";
        return {};
    }
    return output;
}

// Include source identity and modification time so replacing a file invalidates
// the poster, strip, waveform and all preview resolutions together.
QString cacheBase(const Media &media) {
    const QFileInfo source(media.path);
    const auto root = mediaCacheRoot();
    if (root.isEmpty() || !source.isFile()) return {};
    const QByteArray id = source.absoluteFilePath().toUtf8() + '\0'
                          + QByteArray::number(source.size()) + ':'
                          + QByteArray::number(source.lastModified().toMSecsSinceEpoch()) + ':'
                          + QByteArray::number(media.durationMs);
    const QString key = QString::fromLatin1(QCryptographicHash::hash(id, QCryptographicHash::Sha256).toHex());
    return QDir(root).filePath("media-v1/" + key.left(2) + "/" + key);
}

QImage cachedImage(const QString &file, QSize size) {
    QImageReader reader(file, "PNG");
    return reader.size() == size ? reader.read() : QImage{};
}

void cacheImage(const QString &file, const QImage &image) {
    if (image.isNull() || !QDir().mkpath(QFileInfo(file).absolutePath())) return;
    QSaveFile out(file);
    if (out.open(QIODevice::WriteOnly) && image.save(&out, "PNG")) out.commit();
}

QStringList input(const Media &m) {
    return {"-threads", "2", "-protocol_whitelist", "file,pipe", "-i", m.path};
}

QString fit(int w, int h) {
    return QString("scale=%1:%2:force_original_aspect_ratio=decrease,"
                   "pad=%1:%2:(ow-iw)/2:(oh-ih)/2,setsar=1").arg(w).arg(h);
}

QVector<QImage> thumbnails(const Media &m, const QString &base, const MediaCancelled &cancelled) {
    if (m.kind == MediaKind::Audio || m.kind == MediaKind::Text) return {};
    if (m.kind == MediaKind::Image) {
        const auto poster = readPoster(m);
        return poster.isNull() ? QVector<QImage>{} : QVector<QImage>{poster};
    }
    const int count = qBound(1, int((m.durationMs + 749) / 750), maxFrames);
    const QString file = base + ".strip.png";
    const QSize size(thumbWidth, thumbHeight * count);
    QImage strip = cachedImage(file, size);
    if (strip.isNull()) {
        QStringList args{"-v", "error", "-nostdin"};
        // Seek by keyframes on long source files to avoid decoding every frame
        // of a feature-length video just to draw an overview.
        if (m.kind == MediaKind::Video && m.durationMs > 180000) args << "-skip_frame" << "nokey";
        const QString filters = QString("setpts=PTS-STARTPTS,fps=%1/%2:start_time=0:round=up,")
            .arg(count * 1000).arg(m.durationMs) + fit(thumbWidth, thumbHeight);
        args << input(m) << "-map" << "0:V:0" << "-an" << "-vf" << filters
             << "-frames:v" << QString::number(count) << "-pix_fmt" << "rgb24"
             << "-threads" << "1" << "-f" << "rawvideo" << "pipe:1";
        QString error;
        const auto pixels = execute("ffmpeg", args, error, cancelled, {}, 60000);
        const int stride = thumbWidth * thumbHeight * 3;
        const int available = int(pixels.size() / stride);
        if (available < 1) return {};
        const QImage raw(reinterpret_cast<const uchar *>(pixels.constData()), thumbWidth,
                         thumbHeight * available, thumbWidth * 3, QImage::Format_RGB888);
        strip = raw.copy(QRect(QPoint(0,0), size));
        if (strip.isNull()) return {};
        if (available < count) {
            // Some variable-frame-rate clips end just before the last sample.
            QPainter painter(&strip);
            const QRect tail(0, (available-1) * thumbHeight, thumbWidth, thumbHeight);
            for (int i = available; i < count; ++i) painter.drawImage(QPoint(0, i * thumbHeight), raw, tail);
        }
        cacheImage(file, strip);
    }
    QVector<QImage> result;
    for (int i = 0; i < count; ++i)
        result.append(strip.copy(0, i * thumbHeight, thumbWidth, thumbHeight));
    return result;
}

QVector<float> waveform(const Media &m, const QString &base, const MediaCancelled &cancelled) {
    if (!m.hasAudio) return {};
    // 10 ms per peak on short clips. Bound memory for long recordings.
    const int n = int(qBound(qint64(1), (m.durationMs + 9) / 10, qint64(262144)));
    const QString file = base + ".peaks";
    QVector<float> peaks(n, 0.f);
    QFile in(file);
    if (in.open(QIODevice::ReadOnly) && in.size() == 2*n) {
        const auto bytes = in.readAll();
        if (bytes.size() == 2*n) {
            for (int i = 0; i < n; ++i)
                peaks[i] = qFromLittleEndian<quint16>(bytes.constData() + 2*i) / 65535.f;
            return peaks;
        }
    }
    in.close();
    const qint64 frames = qMax<qint64>(1, m.durationMs * waveformRate / 1000);
    qint64 cursor = 0;
    QByteArray pending;
    auto pcm = [&](const QByteArray &chunk) {
        pending.append(chunk);
        const auto end = pending.size() & ~qsizetype(1);
        for (qsizetype j = 0; j < end && cursor < frames; j += 2, ++cursor) {
            const int index = int(cursor * n / frames);
            const int s = qFromLittleEndian<qint16>(pending.constData()+j);
            peaks[index] = qMax(peaks.at(index), qAbs(s) / 32768.f);
        }
        pending.remove(0, end);
    };
    QStringList args{"-v", "error", "-nostdin"};
    args << input(m) << "-vn" << "-map" << "0:a:0" << "-ac" << "1" << "-ar"
         << QString::number(waveformRate) << "-af" << "aresample=async=1:first_pts=0"
         << "-f" << "s16le" << "pipe:1";
    QString error;
    execute("ffmpeg", args, error, cancelled, pcm, 60000);
    if (!error.isEmpty() || !cursor) return {};
    if (QDir().mkpath(QFileInfo(file).absolutePath())) {
        QByteArray bytes(n * 2, '\0');
        for (int i = 0; i < n; ++i)
            qToLittleEndian<quint16>(quint16(qRound(peaks.at(i)*65535)), bytes.data() + i*2);
        QSaveFile out(file);
        if (out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size()) out.commit();
    }
    return peaks;
}

QString proxyFile(const Media &m, int divisor) {
    if (m.kind != MediaKind::Video || (divisor != 2 && divisor != 4 && divisor != 8)) return {};
    const auto base = cacheBase(m);
    return base.isEmpty() ? QString{} : base + QString(m.audioStreams>1?".multi.x%1.mp4":".x%1.mp4").arg(divisor);
}
} // namespace

QImage readPoster(const Media &media) {
    const auto base = cacheBase(media);
    if (base.isEmpty() || media.kind == MediaKind::Text) return {};
    if (media.kind == MediaKind::Audio) {
        QImage icon(240, 136, QImage::Format_RGB32);
        icon.fill(QColor("#223044"));
        QPainter p(&icon);
        p.setPen(QPen(QColor("#9bbffa"), 7, Qt::SolidLine, Qt::RoundCap));
        int x = 60;
        for (int h : {9, 21, 14, 37, 19, 25, 11, 14, 30, 18, 7}) {
            p.drawLine(x, 68 - h, x, 68 + h);
            x += 12;
        }
        return icon;
    }
    const QString file = base + ".poster.png";
    const auto cached = cachedImage(file, QSize(240,136));
    if (!cached.isNull()) return cached;
    QStringList args{"-v", "error", "-nostdin"};
    if (media.kind == MediaKind::Video)
        args << "-ss" << QString::number(qMin<qint64>(500, media.durationMs / 8) / 1000.0, 'f', 3);
    args << input(media) << "-map" << "0:V:0" << "-frames:v" << "1" << "-an"
         << "-vf" << fit(240,136) << "-threads" << "1" << "-c:v" << "png"
         << "-f" << "image2pipe" << "pipe:1";
    QString ignored;
    const auto image = QImage::fromData(execute("ffmpeg", args, ignored), "PNG");
    cacheImage(file, image);
    return image;
}

MediaResult readMedia(const QString &path) {
    MediaResult result;
    Media &m = result.media;
    m.path = QFileInfo(path).absoluteFilePath();
    if (!QFileInfo(m.path).isFile()) {
        result.error = "素材文件不存在。";
        return result;
    }
    const auto data = execute("ffprobe", {
        "-v", "error", "-protocol_whitelist", "file,pipe", "-show_entries",
        "format=format_name,duration:format_tags=creation_time:stream=codec_type,codec_name,width,height,duration:"
        "stream_disposition=attached_pic:stream_tags=rotate,creation_time:stream_side_data=rotation",
        "-of", "json", m.path
    }, result.error);
    if (!result.error.isEmpty()) return result;
    const auto obj = QJsonDocument::fromJson(data).object();
    const auto format = obj["format"].toObject();
    result.recordedAt=format["tags"].toObject()["creation_time"].toString();
    const QString demuxer = format["format_name"].toString();
    double seconds = format["duration"].toString().toDouble();
    QString codec;
    for (const auto &value : obj["streams"].toArray()) {
        const QJsonObject stream = value.toObject();
        if (result.recordedAt.isEmpty()) result.recordedAt=stream["tags"].toObject()["creation_time"].toString();
        const QString type = stream["codec_type"].toString();
        const double streamSeconds = stream["duration"].toString().toDouble();
        if (type == "audio") {
            m.hasAudio = true;
            ++m.audioStreams;
            if (seconds <= 0) seconds = streamSeconds;
        }
        if (type != "video" || m.width || stream["disposition"].toObject()["attached_pic"].toInt()) continue;
        m.width = stream["width"].toInt();
        m.height = stream["height"].toInt();
        codec = stream["codec_name"].toString();
        int rotation = stream["tags"].toObject()["rotate"].toString().toInt();
        for (const auto &side : stream["side_data_list"].toArray())
            rotation = side.toObject()["rotation"].toInt(rotation);
        if (rotation % 180 != 0) qSwap(m.width, m.height);
        if (streamSeconds > 0) seconds = streamSeconds;
    }
    if (m.width > 0 && m.height > 0) {
        if (demuxer == "gif" && codec == "gif" && seconds > 0) {
            m.kind = MediaKind::Gif;
        } else if (demuxer == "image2" || demuxer.endsWith("_pipe") || demuxer == "gif") {
            m.kind = MediaKind::Image;
            seconds = 5;
        }
    } else if (m.hasAudio) {
        m.kind = MediaKind::Audio;
    } else {
        result.error = "没有可用的图片、音频或视频流。";
        return result;
    }
    if (!(seconds >= 0.001 && seconds <= 604800)) {
        result.error = "素材时长无效或超过 7 天。";
        return result;
    }
    m.durationMs = qRound64(seconds * 1000.0);
    result.poster = readPoster(m);
    if ((m.kind == MediaKind::Image || m.kind == MediaKind::Gif) && result.poster.isNull())
        result.error = "无法解码图片，请检查文件或 FFmpeg 支持。";
    return result;
}

MediaAnalysis analyzeMedia(const Media &media, const MediaCancelled &cancelled) {
    MediaAnalysis result;
    const auto base = cacheBase(media);
    if (base.isEmpty() || media.durationMs < 1 || stopped(cancelled)) return result;
    result.frames = thumbnails(media, base, cancelled);
    if (!stopped(cancelled)) result.samples = waveform(media, base, cancelled);
    return result;
}

QString proxyPath(const Media &media, int divisor) {
    const auto path = proxyFile(media, divisor);
    if (path.isEmpty()) return {};
    const QFileInfo file(path);
    return file.isFile() && file.size() > 0 ? path : QString{};
}

QString createProxy(const Media &media, int divisor, QString &error, const MediaCancelled &cancelled) {
    error.clear();
    const auto dest = proxyFile(media, divisor);
    if (dest.isEmpty()) { error = "仅支持视频素材的 1/2、1/4 或 1/8 代理。"; return {}; }
    if (stopped(cancelled)) { error = "代理生成已取消。"; return {}; }
    if (QFileInfo(dest).size() > 0) return dest;
    const QString folder = QFileInfo(dest).absolutePath();
    if (!QDir().mkpath(folder)) { error = "无法创建代理缓存目录。"; return {}; }
    QTemporaryDir work(QDir(folder).filePath(".proxy-XXXXXX"));
    if (!work.isValid()) { error = work.errorString(); return {}; }
    const auto output = work.filePath("preview.mp4");
    const int w = qMax(2, media.width / (2 * divisor) * 2);
    const int h = qMax(2, media.height / (2 * divisor) * 2);
    QStringList args{"-v", "error", "-nostdin", "-progress", "pipe:1", "-nostats"};
    args << input(media) << "-map" << "0:V:0" << "-map" << "0:a?" << "-map_metadata" << "-1"
         << "-vf" << QString("scale=%1:%2:flags=fast_bilinear").arg(w).arg(h)
         << "-pix_fmt" << "yuv420p" << "-c:v" << "mpeg4" << "-q:v" << "3"
         << "-g" << "12" << "-threads" << "2" << "-c:a" << "aac" << "-b:a" << "128k" << output;
    execute("ffmpeg", args, error, cancelled, [](const QByteArray &) {}, 120000);
    if (!error.isEmpty()) return {};
    if (proxyFile(media, divisor) != dest) { error = "生成代理期间原片已变更。"; return {}; }
    // Rename only after a complete encode. A parallel job may already have published it.
    if (QFileInfo(output).size() > 0 && (QFile::rename(output, dest) || QFileInfo(dest).size() > 0))
        return dest;
    error = "无法保存代理文件，请检查缓存目录和磁盘空间。";
    return {};
}
