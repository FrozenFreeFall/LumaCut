#pragma once

#include <QImage>
#include <QString>
#include <QVector>
#include <QtMath>

struct Media {
    QString path;
    qint64 durationMs = 0;
    int width = 0;
    int height = 0;
    bool hasAudio = false;
};

struct Clip {
    Media media;
    qint64 inMs = 0;
    qint64 outMs = 0;  // exclusive source time
    double speed = 1.0;
    double volume = 1.0;
    QString caption;

    qint64 duration() const { return qMax<qint64>(1, qRound64((outMs - inMs) / speed)); }
};

struct Project {
    QVector<Clip> clips;
    QVector<Media> library;
    int width = 1920;
    int height = 1080;
    int fps = 30;

    qint64 startOf(int index) const {
        qint64 t = 0;
        for (int i = 0; i < index && i < clips.size(); ++i) t += clips[i].duration();
        return t;
    }
    qint64 duration() const { return startOf(int(clips.size())); }
    int indexAt(qint64 ms) const {
        for (int i = 0; i < clips.size(); ++i) {
            ms -= clips[i].duration();
            if (ms < 0) return i;
        }
        return int(clips.size()) - 1;
    }
    int mediaIndex(const QString &path) const;
    bool split(qint64 positionMs);
    bool trim(int index, qint64 inMs, qint64 outMs);
    bool save(const QString &fileName, QString &error) const;
    bool load(const QString &fileName, QString &error);
};

QString timeCode(qint64 ms);
QImage captionImage(const QString &caption, QSize frameSize);
