#pragma once

#include "Types.h"
#include <QProcess>
#include <QTemporaryDir>
#include <memory>

inline double normalizedFps(double fps) {
    for(int n:{24000,30000,60000,120000}) if(qAbs(fps-n/1001.)<0.00051) return n/1001.;
    return fps;
}
inline QString ffmpegRate(double fps) {
    for(int n:{24000,30000,60000,120000}) if(qAbs(fps-n/1001.)<0.00051) return QString::number(n)+"/1001";
    return QString::number(fps,'g',12);
}
struct ExportOptions {
    QString encoder = "libx264";
    int width = 0, height = 0;
    double fps = 0;    // 0 inherits the project setting
    int videoKbps = 0, audioKbps = 192, crf = 18; // 0 video bitrate selects quality mode
    QString preset = "veryfast";
    qint64 startMs = 0, endMs = 0;         // exclusive end, 0 means project end
    bool fallback = true, preview = false;
    bool hardwareDecode = false;
    bool alpha = false, sequence = false, inspect = false;
    QString title{}, author{}, cover{};
    enum SubtitleMode { Burn, External, Embed, Omit } subtitles = Burn;
};

class Exporter final : public QObject {
    Q_OBJECT
public:
    explicit Exporter(QObject *parent = nullptr);
    ~Exporter() override;
    // Blocking. Invoke on a worker: every advertised hardware encoder is smoke-tested.
    static QStringList availableEncoders(const QString &ffmpegPath);
    // Pure preflight shared with the headless editor. endMs must be resolved.
    static QString validateSources(const Project &project, const ExportOptions &options,
                                   const QString &suffix, const QString &output = {});
    void start(const Project &project, const QString &output, const QString &ffmpegPath,
               const QString &encoder);
    void start(const Project &project, const QString &output, const QString &ffmpegPath,
               const ExportOptions &options);
    void cancel();
    void pauseBetweenParts(bool paused);
    bool isRunning() const { return running_; }

signals:
    void progress(int percent);
    void status(const QString &message);
    void finished(bool success, const QString &message);

private:
    void prepare();
    void runNext();
    bool trySoftware();
    void readProgress();
    void processFinished(int exitCode, QProcess::ExitStatus status);
    void complete(bool success, const QString &message);

    std::unique_ptr<QTemporaryDir> work_;
    QProcess process_;
    Project project_;
    ExportOptions options_;
    QString output_, suffix_, fallbackMessage_;
    QVector<qint64> cuts_;
    QByteArray errors_, pending_;
    int index_ = 0;
    bool running_ = false, cancelled_ = false, probing_ = false;
    bool video_ = true, audio_ = true;
    bool muxing_ = false, inspecting_ = false, paused_ = false, waiting_ = false;
    QString inspection_;
    void publishResult();
};
