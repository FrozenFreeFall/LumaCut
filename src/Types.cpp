#include "Types.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QSaveFile>
#include <QThread>

int Project::mediaIndex(const QString &path) const {
    for (int i = 0; i < library.size(); ++i)
        if (library[i].path.compare(path, Qt::CaseInsensitive) == 0) return i;
    return -1;
}

bool Project::split(qint64 positionMs) {
    const int index = indexAt(positionMs);
    if (index < 0 || positionMs < 0 || positionMs >= duration()) return false;
    Clip right = clips.at(index);
    const qint64 cut = right.inMs + qRound64((positionMs - startOf(index)) * right.speed);
    if (cut - right.inMs < 100 || right.outMs - cut < 100) return false;
    right.inMs = cut;
    clips[index].outMs = cut;
    clips.insert(index + 1, right);
    return true;
}

bool Project::trim(int index, qint64 inMs, qint64 outMs) {
    if (index < 0 || index >= clips.size()) return false;
    Clip &clip = clips[index];
    if (inMs < 0 || outMs > clip.media.durationMs ||
        outMs - inMs < qMin<qint64>(100, clip.media.durationMs) ||
        (inMs == clip.inMs && outMs == clip.outMs)) return false;
    clip.inMs = inMs;
    clip.outMs = outMs;
    return true;
}

bool Project::save(const QString &fileName, QString &error) const {
    QJsonArray sources, edits;
    const QDir root = QFileInfo(fileName).absoluteDir();
    QHash<QString, int> indices;
    for (const Media &m : library) {
        indices.insert(m.path, int(sources.size()));
        sources.append(QJsonObject{{"file", root.relativeFilePath(m.path)}, {"duration", m.durationMs},
                                   {"w", m.width}, {"h", m.height}, {"audio", m.hasAudio}});
    }
    for (const Clip &c : clips) {
        if (!indices.contains(c.media.path)) {
            error = QStringLiteral("素材库中找不到片段对应的文件。");
            return false;
        }
        edits.append(QJsonObject{{"source", indices.value(c.media.path)}, {"in", c.inMs}, {"out", c.outMs},
                                  {"speed", c.speed}, {"volume", c.volume}, {"caption", c.caption}});
    }
    const QByteArray bytes = QJsonDocument(QJsonObject{
        {"format", "LumaCut"}, {"version", 1}, {"width", width}, {"height", height}, {"fps", fps},
        {"library", sources}, {"clips", edits}
    }).toJson();
    // A recently read target can briefly be locked against replacement on
    // Windows. Retry the entire atomic save, never truncate the target.
    for (unsigned long delay : {0UL, 15UL, 35UL, 70UL}) {
        if (delay) QThread::msleep(delay);
        QSaveFile file(fileName);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
            error = file.errorString();
            return false;
        }
        if (file.commit()) {
            error.clear();
            return true;
        }
        error = file.errorString();
        if (file.error() != QFileDevice::RenameError && file.error() != QFileDevice::PermissionsError)
            break;
    }
    return false;
}

bool Project::load(const QString &fileName, QString &error) {
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    error = QStringLiteral("工程损坏、格式不兼容或包含无效参数。");
    if (file.size() > 64 * 1024 * 1024) return false;
    const QJsonObject obj = QJsonDocument::fromJson(file.readAll()).object();
    if (obj["format"].toString() != "LumaCut" || obj["version"].toInt() != 1 ||
        !obj["library"].isArray() || !obj["clips"].isArray()) return false;
    Project next;
    next.width = obj["width"].toInt();
    next.height = obj["height"].toInt();
    next.fps = obj["fps"].toInt();
    if (next.width < 64 || next.width > 4096 || next.width % 2 ||
        next.height < 64 || next.height > 4096 || next.height % 2 ||
        next.fps < 1 || next.fps > 60) return false;
    const QDir root = QFileInfo(fileName).absoluteDir();
    for (const auto &item : obj["library"].toArray()) {
        const QJsonObject s = item.toObject();
        const QString path = s["file"].toString();
        Media m{QDir::cleanPath(root.absoluteFilePath(path)), s["duration"].toInteger(),
                s["w"].toInt(), s["h"].toInt(), s["audio"].toBool()};
        if (path.isEmpty() || path.contains(QChar::Null) || m.width <= 0 || m.height <= 0 ||
            m.durationMs <= 0 || m.durationMs > 604800000 || next.mediaIndex(m.path) >= 0)
            return false;
        next.library.append(m);
    }
    for (const auto &item : obj["clips"].toArray()) {
        const QJsonObject s = item.toObject();
        const int source = s["source"].toInt(-1);
        if (source < 0 || source >= next.library.size()) return false;
        Clip c{next.library.at(source), s["in"].toInteger(-1), s["out"].toInteger(-1),
               s["speed"].toDouble(-1), s["volume"].toDouble(-1), s["caption"].toString()};
        if (c.inMs < 0 || c.outMs > c.media.durationMs ||
            c.outMs - c.inMs < qMin<qint64>(100, c.media.durationMs) ||
            c.speed < 0.25 || c.speed > 4 || c.volume < 0 || c.volume > 1 || c.caption.size() > 100)
            return false;
        next.clips.append(c);
    }
    *this = std::move(next);
    error.clear();
    return true;
}

QString timeCode(qint64 ms) {
    ms = qMax<qint64>(0, ms);
    return QStringLiteral("%1:%2:%3.%4")
        .arg(ms / 3600000, 2, 10, QChar('0')).arg(ms / 60000 % 60, 2, 10, QChar('0'))
        .arg(ms / 1000 % 60, 2, 10, QChar('0')).arg(ms % 1000, 3, 10, QChar('0'));
}

QImage captionImage(const QString &caption, QSize frameSize) {
    if (caption.trimmed().isEmpty() || frameSize.isEmpty()) return {};
    QImage image(frameSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    const int w = frameSize.width(), h = frameSize.height();
    const int size = qMax(4, qRound(qMin(w, h) * 0.049));
    QFont font("Microsoft YaHei UI");
    font.setPixelSize(size);
    font.setWeight(QFont::DemiBold);
    p.setFont(font);
    const int flags = Qt::AlignCenter | Qt::TextWrapAnywhere;
    const QRect box(0, 0, int(w * 0.85), int(h * 0.75));
    QRect text = p.boundingRect(box, flags, caption);
    text.moveCenter({w / 2, int(h * 0.902) - text.height() / 2});
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 155));
    p.drawRoundedRect(text.adjusted(-size / 2, -size / 5, size / 2, size / 5), size * 0.18, size * 0.18);
    p.setPen(Qt::white);
    p.drawText(text, flags, caption);
    return image;
}
