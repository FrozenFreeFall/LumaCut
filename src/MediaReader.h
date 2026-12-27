#pragma once
#include "Types.h"
#include <functional>
#include <QSet>

struct MediaResult {
    Media media;
    QImage poster;
    QString error;
    QString recordedAt{};
};

struct MediaAnalysis {
    QVector<QImage> frames; // equally spaced over the entire source
    QVector<float> samples; // absolute PCM peaks, 0..1
};

using MediaCancelled = std::function<bool()>;

QString mediaCacheRoot();
struct CacheInfo {
    qint64 size=0;
    int files=0,proxies=0,removed=0,failed=0;
};
// Negative limit only measures. Never touches unrecognized files.
CacheInfo maintainMediaCache(qint64 limit=-1,bool proxiesOnly=false,const QSet<QString> &keep={});
QString toolPath(const QString &name);
// Designed to run on a bounded worker pool, never on the GUI thread.
MediaResult readMedia(const QString &path);
QImage readPoster(const Media &media);
MediaAnalysis analyzeMedia(const Media &media, const MediaCancelled &cancelled = {});
// Only completed proxies are visible. A miss returns an empty string.
QString proxyPath(const Media &media, int divisor);
QString createProxy(const Media &media, int divisor, QString &error,
                    const MediaCancelled &cancelled = {});
