#pragma once

#include "Types.h"
#include <QProcess>
#include <QTemporaryDir>
#include <memory>

class Exporter final : public QObject {
    Q_OBJECT
public:
    explicit Exporter(QObject *parent = nullptr);
    ~Exporter() override;
    void start(const Project &project, const QString &output, const QString &ffmpegPath,
               const QString &encoder);
    void cancel();
    bool isRunning() const { return running_; }

signals:
    void progress(int percent);
    void finished(bool success, const QString &message);

private:
    void prepare();
    void runNext();
    QStringList clipArguments(const Clip &clip);
    void readProgress();
    void processFinished(int exitCode, QProcess::ExitStatus status);
    void complete(bool success, const QString &message);

    std::unique_ptr<QTemporaryDir> work_;
    QProcess process_;
    Project project_;
    QString output_, encoder_;
    QByteArray errors_, pending_;
    int index_ = 0;
    bool running_ = false;
    bool cancelled_ = false;
    qint64 totalMs_ = 0;
    qint64 elapsedMs_ = 0;
    qint64 frames_ = 0;
};
