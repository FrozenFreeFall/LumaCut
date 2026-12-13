#include "Exporter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTimer>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <cstdio>
#endif

namespace {
QString seconds(qint64 ms)
{
    return QString::number(ms / 1000.0, 'f', 3);
}

// Always stage on the destination volume. Never truncate an existing export
// while encoding, or leave a partially encoded movie under the chosen name.
bool publish(const QString &from, const QString &to)
{
#ifdef Q_OS_WIN
    return MoveFileExW(QDir::toNativeSeparators(from).toStdWString().c_str(),
                       QDir::toNativeSeparators(to).toStdWString().c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
#endif
}

QString audioFilter(const Clip &clip, qint64 samples)
{
    QString chain;
    if (clip.media.hasAudio && clip.volume > 0) {
        chain = "[0:a:0]aresample=48000:async=1:first_pts=0,"
                "aformat=sample_fmts=fltp:channel_layouts=stereo,";
        // Keep each tempo stage in the pitch-preserving 0.5–2.0 range.
        double tempo = clip.speed;
        if (tempo < 0.5 || tempo > 2.0) {
            tempo = qSqrt(tempo);
            chain += "atempo=" + QString::number(tempo, 'g', 10) + ",";
        }
        if (tempo != 1.0)
            chain += "atempo=" + QString::number(tempo, 'g', 10) + ",";
        chain += "volume=" + QString::number(clip.volume, 'f', 6) + ",apad,";
    } else {
        chain = "anullsrc=r=48000:cl=stereo,";
    }
    return chain + QString("atrim=end_sample=%1,asetpts=N/SR/TB[a]").arg(samples);
}
} // namespace

Exporter::Exporter(QObject *parent) : QObject(parent)
{
    connect(&process_, &QProcess::readyReadStandardOutput, this, &Exporter::readProgress);
    connect(&process_, &QProcess::readyReadStandardError, this, [this] {
        errors_ = (errors_ + process_.readAllStandardError()).right(4096);
    });
    connect(&process_, &QProcess::started, this, [this] {
        if (cancelled_) process_.kill();
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            complete(false, tr("无法启动 FFmpeg，请检查程序路径。\n%1").arg(process_.errorString()));
    });
    connect(&process_, &QProcess::finished, this, &Exporter::processFinished);
}

Exporter::~Exporter()
{
    process_.disconnect(this);
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished();
    }
}

void Exporter::start(const Project &project, const QString &output, const QString &ffmpegPath,
                     const QString &encoder)
{
    if (running_) return;
    running_ = true;
    cancelled_ = false;
    index_ = 0;
    elapsedMs_ = frames_ = 0;
    project_ = project;
    output_ = QFileInfo(output).absoluteFilePath();
    encoder_ = encoder;
    process_.setProgram(ffmpegPath);
    QTimer::singleShot(0, this, &Exporter::prepare);
}

void Exporter::prepare()
{
    if (cancelled_) return complete(false, tr("导出已取消"));
    if (project_.clips.isEmpty() || project_.width < 2 || project_.height < 2
        || project_.width % 2 || project_.height % 2 || project_.fps <= 0)
        return complete(false, tr("请检查时间线、画布尺寸和帧率。"));
    if (encoder_ != "libx264" && encoder_ != "h264_nvenc" &&
        encoder_ != "h264_qsv" && encoder_ != "h264_amf")
        return complete(false, tr("不支持所选编码器。"));
    const QFileInfo dest(output_);
    if (dest.suffix().compare("mp4", Qt::CaseInsensitive) != 0 ||
        dest.isSymLink() || (dest.exists() && !dest.isFile()))
        return complete(false, tr("请选择有效的 MP4 输出文件。"));
    for (const auto &media : std::as_const(project_.library)) {
        if (QFileInfo(media.path) == dest)
            return complete(false, tr("导出路径不能覆盖素材库中的文件。"));
    }
    for (const auto &clip : std::as_const(project_.clips)) {
        const QFileInfo source(clip.media.path);
        if (!source.isFile())
            return complete(false, tr("素材文件不存在。\n%1").arg(clip.media.path));
        if (source == dest)
            return complete(false, tr("导出路径不能覆盖原始素材。"));
        if (clip.inMs < 0 || clip.outMs <= clip.inMs || clip.outMs > clip.media.durationMs ||
            !(clip.speed >= 0.25 && clip.speed <= 4) || !(clip.volume >= 0 && clip.volume <= 1))
            return complete(false, tr("片段参数无效。\n%1").arg(clip.media.path));
    }
    totalMs_ = project_.duration();
    work_ = std::make_unique<QTemporaryDir>(dest.dir().filePath(".lumacut-XXXXXX"));
    if (!work_->isValid())
        return complete(false, tr("无法在目标文件夹中创建临时文件，请检查写入权限。"));
    process_.setWorkingDirectory(work_->path());
    if (project_.clips.size() > 1) {
        QByteArray manifest = "ffconcat version 1.0\n";
        for (int i = 0; i < project_.clips.size(); ++i)
            manifest += "file " + QByteArray::number(i) + ".mov\n";
        QFile list(work_->filePath("parts.ffconcat"));
        if (!list.open(QIODevice::WriteOnly) || list.write(manifest) != manifest.size() || !list.flush()) {
            list.close();
            return complete(false, tr("写入临时文件失败，请检查可用磁盘空间。"));
        }
    }
    emit progress(0);
    runNext();
}

QStringList Exporter::clipArguments(const Clip &clip)
{
    const int fps = project_.fps;
    // Round cumulative time, not individual clips. This keeps the audio aligned
    // to the frame grid even after hundreds of fractional-frame edits.
    const qint64 endFrame = qMax(frames_ + 1, qRound64((elapsedMs_ + clip.duration()) * fps / 1000.0));
    const qint64 samples = qRound64(endFrame * 48000.0 / fps) - qRound64(frames_ * 48000.0 / fps);
    const qint64 count = endFrame - frames_;
    frames_ = endFrame;

    QStringList args{"-ss", seconds(clip.inMs), "-t", seconds(clip.outMs - clip.inMs),
                     "-i", QFileInfo(clip.media.path).absoluteFilePath()};
    QString graph = QString(
        "[0:v:0]settb=AVTB,setpts=(PTS-STARTPTS)/%1,"
        "tpad=stop_mode=clone:stop_duration=%2,fps=%3:start_time=0,trim=end_frame=%4,"
        "scale=w='max(2,trunc(min(%5,%6*dar)/2)*2)':h='max(2,trunc(min(%6,%5/dar)/2)*2)',"
        "setsar=1,pad=%5:%6:(ow-iw)/2:(oh-ih)/2:black,format=yuv420p")
        .arg(QString::number(clip.speed, 'g', 10), seconds(clip.duration() + 1000))
        .arg(fps).arg(count).arg(project_.width).arg(project_.height);
    if (!clip.caption.trimmed().isEmpty()) {
        const auto image = captionImage(clip.caption, {project_.width, project_.height});
        if (!image.save(work_->filePath("title.png"))) return {};
        args << "-i" << "title.png";
        graph += "[base];[base][1:v:0]overlay=eof_action=repeat";
    }
    graph += "[v];" + audioFilter(clip, samples);
    args << "-filter_complex" << graph << "-map" << "[v]" << "-map" << "[a]"
         << "-map_metadata" << "-1" << "-map_chapters" << "-1"
         << "-c:v" << encoder_ << "-pix_fmt" << "yuv420p"
         << "-video_track_timescale" << QString::number(fps * 1000);
    if (encoder_ == "libx264") {
        args << "-preset" << "veryfast" << "-crf" << "18";
    } else {
        const int kbps = qBound(2000, qRound(project_.width * project_.height * 0.16 * fps / 1000), 100000);
        args << "-b:v" << QString::number(kbps) + "k";
    }
    if (project_.clips.size() == 1) {
        args << "-c:a" << "aac" << "-b:a" << "192k" << "-movflags" << "+faststart" << "movie.mp4";
    } else {
        // Bounded command line and decoder memory. PCM avoids a fresh AAC
        // encoder delay at every cut. The final pass copies the H.264 stream.
        args << "-c:a" << "pcm_s16le" << QString::number(index_) + ".mov";
    }
    return args;
}

void Exporter::runNext()
{
    if (cancelled_) return complete(false, tr("导出已取消"));
    pending_.clear();
    errors_.clear();
    QStringList args{"-nostdin", "-hide_banner", "-loglevel", "error", "-abort_on", "empty_output_stream",
                     "-progress", "pipe:1", "-nostats", "-y"};
    if (index_ < project_.clips.size()) {
        const auto part = clipArguments(project_.clips.at(index_));
        if (part.isEmpty()) return complete(false, tr("无法生成字幕图层，请检查可用磁盘空间。"));
        args << part;
    } else {
        args << "-f" << "concat" << "-safe" << "1" << "-i" << "parts.ffconcat"
             << "-map" << "0:v:0" << "-map" << "0:a:0" << "-c:v" << "copy"
             << "-c:a" << "aac" << "-b:a" << "192k" << "-movflags" << "+faststart" << "movie.mp4";
    }
    process_.setArguments(args);
    process_.start();
}

void Exporter::readProgress()
{
    pending_ += process_.readAllStandardOutput();
    qsizetype end;
    while ((end = pending_.indexOf('\n')) >= 0) {
        const auto line = pending_.left(end).trimmed();
        pending_.remove(0, end + 1);
        if (!line.startsWith("out_time_us=")) continue;
        const qint64 time = qMax<qint64>(0, line.mid(12).toLongLong() / 1000);
        if (index_ == project_.clips.size()) {
            emit progress(qMin(99, 95 + int(5 * time / totalMs_)));
        } else {
            const qint64 done = elapsedMs_ + qMin(time, project_.clips.at(index_).duration());
            const int maxPercent = project_.clips.size() == 1 ? 99 : 95;
            emit progress(int(maxPercent * done / totalMs_));
        }
    }
}

void Exporter::processFinished(int code, QProcess::ExitStatus status)
{
    if (cancelled_) return complete(false, tr("导出已取消"));
    if (code != 0 || status != QProcess::NormalExit) {
        const auto detail = QString::fromUtf8(errors_ + process_.readAllStandardError()).trimmed();
        const auto hint = encoder_ == "libx264" ? tr("请检查素材和 FFmpeg 的 libx264 支持。")
                                                : tr("请检查显卡驱动，或改用软件编码。");
        return complete(false, tr("导出失败。%1\n%2").arg(hint, detail));
    }
    if (project_.clips.size() > 1 && index_ < project_.clips.size()) {
        elapsedMs_ += project_.clips.at(index_++).duration();
        QTimer::singleShot(0, this, &Exporter::runNext);
        return;
    }
    const QString result = work_->filePath("movie.mp4");
    if (QFileInfo(result).size() <= 0 || !publish(result, output_))
        return complete(false, tr("无法写入目标文件，请检查文件是否被占用或磁盘空间是否充足。"));
    emit progress(100);
    complete(true, tr("视频已导出至\n%1").arg(QDir::toNativeSeparators(output_)));
}

void Exporter::cancel()
{
    if (!running_) return;
    cancelled_ = true;
    if (process_.state() == QProcess::Running) process_.kill();
}

void Exporter::complete(bool success, const QString &message)
{
    work_.reset();
    project_ = {};
    running_ = false;
    emit finished(success, message);
}
