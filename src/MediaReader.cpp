#include "MediaReader.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

QString toolPath(const QString &name) {
    const QString root = QCoreApplication::applicationDirPath();
    const QString local = QStandardPaths::findExecutable(name, {root, root + "/tools"});
    return local.isEmpty() ? QStandardPaths::findExecutable(name) : local;
}

static QByteArray execute(const QString &tool, const QStringList &args, QString &error) {
    const QString exe = toolPath(tool);
    if (exe.isEmpty()) {
        error = QString("缺少 %1.exe，请将它放在程序目录或加入 PATH。").arg(tool);
        return {};
    }
    QProcess process;
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(exe, args);
    if (!process.waitForStarted(5000) || !process.waitForFinished(20000)) {
        error = process.errorString();
        process.kill();
        process.waitForFinished(1000);
        return {};
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        error = QString::fromUtf8(process.readAllStandardError()).trimmed().left(400);
        if (error.isEmpty()) error = QStringLiteral("无法读取文件。");
        return {};
    }
    return process.readAllStandardOutput();
}

QImage readPoster(const Media &media) {
    QString ignored;
    const auto bytes = execute("ffmpeg", {
        "-v", "error", "-nostdin", "-ss", QString::number(qMin<qint64>(500, media.durationMs / 8) / 1000.0, 'f', 3),
        "-threads", "2", "-protocol_whitelist", "file,pipe", "-i", media.path,
        "-map", "0:V:0", "-frames:v", "1", "-an", "-vf",
        "scale=240:136:force_original_aspect_ratio=decrease,pad=240:136:(ow-iw)/2:(oh-ih)/2,setsar=1",
        "-c:v", "png", "-f", "image2pipe", "pipe:1"
    }, ignored);
    return QImage::fromData(bytes, "PNG");
}

MediaResult readMedia(const QString &path) {
    MediaResult result;
    result.media.path = path;
    const QByteArray data = execute("ffprobe", {
        "-v", "error", "-protocol_whitelist", "file,pipe", "-show_entries",
        "format=duration:stream=codec_type,width,height,duration:stream_disposition=attached_pic:stream_tags=rotate:stream_side_data=rotation",
        "-of", "json", path
    }, result.error);
    if (!result.error.isEmpty()) return result;
    const QJsonObject obj = QJsonDocument::fromJson(data).object();
    double seconds = obj["format"].toObject()["duration"].toString().toDouble();
    Media &m = result.media;
    for (const auto &value : obj["streams"].toArray()) {
        const QJsonObject stream = value.toObject();
        const QString type = stream["codec_type"].toString();
        if (type == "audio") m.hasAudio = true;
        if (type != "video" || m.width || stream["disposition"].toObject()["attached_pic"].toInt()) continue;
        m.width = stream["width"].toInt();
        m.height = stream["height"].toInt();
        int rotation = stream["tags"].toObject()["rotate"].toString().toInt();
        for (const auto &side : stream["side_data_list"].toArray())
            rotation = side.toObject()["rotation"].toInt(rotation);
        if (rotation % 180 != 0) qSwap(m.width, m.height);
        const double videoDuration = stream["duration"].toString().toDouble();
        if (videoDuration > 0) seconds = videoDuration;
    }
    if (m.width < 1 || m.height < 1 || !(seconds >= 0.001 && seconds <= 604800)) {
        result.error = QStringLiteral("没有可用的视频流或无法获取有效时长。");
        return result;
    }
    m.durationMs = qRound64(seconds * 1000.0);
    result.poster = readPoster(m);
    return result;
}
