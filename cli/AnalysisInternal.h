#pragma once
#include "Cli.h"

namespace cli::analysis {
using Json = QJsonObject;
using Array = QJsonArray;
struct Source {
    Media media;
    qint64 start, end;
    qint64 duration() const {return end-start;}
};
void checkStop(const Context &ctx);
void stream(Context &ctx, const QString &program, const QStringList &args,
            const std::function<void(const QByteArray &)> &consume, const QString &stdinFile={});
QString ffmpeg();
QString seconds(qint64 ms);
Source source(Context &ctx, const Json &a, bool allowAudio=false);
QImage frameAt(Context &ctx, const Media &m, qint64 at, int maxSize);
QVector<qint64> timesFor(const Source &s, const Json &a, int count);
struct Cut {
    qint64 time;
    double score;
};
QVector<Cut> scenes(Context &ctx, const Source &s, const Json &a, int weight=100);
Json streams(Context &ctx, const Source &s);
}
