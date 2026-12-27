#include "Exporter.h"
#include "RenderGraph.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTimer>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <cstdio>
#endif

namespace {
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

const QStringList software{"libx264", "libx265", "libsvtav1", "libaom-av1", "libvpx-vp9"};
const QStringList hardware{"h264_nvenc", "h264_qsv", "h264_amf", "hevc_nvenc", "hevc_qsv",
                           "hevc_amf", "av1_nvenc", "av1_qsv", "av1_amf"};
const QStringList audioFormats{"mp3", "m4a", "wav", "flac", "aac", "ogg", "opus"};
const QStringList videoFormats{"mp4", "mkv", "mov", "webm", "gif", "png"};

QStringList probe(const QString &encoder, int width, int height, double fps)
{
    return {"-nostdin", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i",
            QString("color=s=%1x%2:r=%3").arg(width).arg(height).arg(ffmpegRate(fps)),
            "-frames:v", "1", "-pix_fmt", "yuv420p", "-c:v", encoder, "-f", "null", "-"};
}

void videoOptions(QStringList &args, const ExportOptions &o)
{
    args << "-c:v" << o.encoder << "-pix_fmt" << "yuv420p";
    const bool fast = o.preset.contains("fast");
    if (o.encoder == "libx264" || o.encoder == "libx265") {
        args << "-preset" << o.preset;
        if (o.encoder == "libx265") args << "-x265-params" << "log-level=error";
    } else if (o.encoder == "libsvtav1") {
        args << "-preset" << (fast ? "10" : o.preset == "medium" ? "7" : "4");
    } else if (o.encoder == "libaom-av1" || o.encoder == "libvpx-vp9") {
        args << "-cpu-used" << (fast ? "8" : o.preset == "medium" ? "4" : "2") << "-row-mt" << "1";
        if (!o.videoKbps) args << "-b:v" << "0";
    } else if (o.encoder.endsWith("_nvenc")) {
        args << "-preset" << (fast ? "p2" : o.preset == "medium" ? "p4" : "p6");
    } else if (o.encoder.endsWith("_qsv")) {
        args << "-preset" << (fast ? "veryfast" : o.preset == "medium" ? "medium" : "slow");
    } else if (o.encoder.endsWith("_amf")) {
        args << "-quality" << (fast ? "speed" : o.preset == "medium" ? "balanced" : "quality");
    }
    if (o.videoKbps) {
        args << "-b:v" << QString::number(o.videoKbps) + "k";
    } else if (o.encoder.endsWith("_nvenc")) {
        args << "-rc" << "vbr" << "-cq" << QString::number(o.crf) << "-b:v" << "0";
    } else if (o.encoder.endsWith("_qsv")) {
        args << "-global_quality" << QString::number(o.crf);
    } else if (o.encoder.endsWith("_amf")) {
        args << "-rc" << "cqp" << "-qp_i" << QString::number(o.crf) << "-qp_p" << QString::number(o.crf);
    } else {
        args << "-crf" << QString::number(o.crf);
    }
    if (o.preview) args << "-g" << QString::number(int(o.fps / 2 + 1));
}

void audioOptions(QStringList &args, const QString &suffix, int kbps)
{
    if (suffix == "wav") args << "-c:a" << "pcm_s16le";
    else if (suffix == "flac") args << "-c:a" << "flac";
    else {
        const QString codec = suffix == "mp3" ? "libmp3lame" : suffix == "ogg" ? "libvorbis" :
                              suffix == "webm" || suffix == "opus" ? "libopus" : "aac";
        args << "-c:a" << codec << "-b:a" << QString::number(kbps) + "k";
    }
}

QString partName(int index, const QString &encoder, bool video)
{
    // MOV preserves frame timing exactly for AVC/HEVC. Use a container that
    // also accepts PCM for AV1, VP9, and the lossless GIF staging stream.
    const bool mkv = encoder.contains("av1") || encoder.contains("aom") ||
                     encoder.contains("vp9") || encoder == "gif";
    return QString::number(index) + (!video ? ".wav" : mkv ? ".mkv" : ".mov");
}

} // namespace

QStringList Exporter::availableEncoders(const QString &ffmpegPath)
{
    QProcess process;
    auto test = [&](const QStringList &args) {
        process.start(ffmpegPath, args);
        if (!process.waitForFinished(6000)) {
            process.kill();
            process.waitForFinished(1000);
            return false;
        }
        return process.exitStatus() == QProcess::NormalExit && !process.exitCode();
    };
    if (!test({"-hide_banner", "-encoders"})) return {};
    const auto names = process.readAllStandardOutput();
    QStringList result;
    for (const auto &name : software + hardware) {
        if (!names.contains(" " + name.toUtf8() + " ")) continue;
        if (software.contains(name) || test(probe(name, 640, 360, 30))) result << name;
    }
    return result;
}

Exporter::Exporter(QObject *parent) : QObject(parent)
{
    connect(&process_, &QProcess::readyReadStandardOutput, this, &Exporter::readProgress);
    connect(&process_, &QProcess::readyReadStandardError, this, [this] {
        errors_ = (errors_ + process_.readAllStandardError()).right(inspecting_?262144:4096);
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
    ExportOptions settings;
    settings.encoder = encoder;
    start(project, output, ffmpegPath, settings);
}

void Exporter::start(const Project &project, const QString &output, const QString &ffmpegPath,
                     const ExportOptions &options)
{
    if (running_) return;
    running_ = true;
    cancelled_ = probing_ = false;
    muxing_=inspecting_=paused_=waiting_=false;
    inspection_.clear();
    index_ = 0;
    project_ = project;
    output_ = QFileInfo(output).absoluteFilePath();
    suffix_ = QFileInfo(output).suffix().toLower();
    options_ = options;
    fallbackMessage_.clear();
    process_.setProgram(ffmpegPath);
    QTimer::singleShot(0, this, &Exporter::prepare);
}

QString Exporter::validateSources(const Project &p, const ExportOptions &o, const QString &suffix, const QString &output)
{
    const bool video = videoFormats.contains(suffix);
    const bool audio = suffix != "gif" && suffix != "png";
    const QFileInfo dest(output);
    for (const auto &media : p.library) {
        if (!output.isEmpty() && QFileInfo(media.path) == dest)
            return tr("导出路径不能覆盖素材库中的文件。");
    }
    qint64 mainTime = 0;
    for (const Clip &clip : p.clips) {
        if (clip.track < 0 || clip.track >= p.tracks.size() ||
            clip.inMs < 0 || clip.outMs <= clip.inMs || !(clip.speed >= .25 && clip.speed <= 4) ||
            !(clip.volume >= 0 && clip.volume <= 4) ||
            (!clip.isImage() && !clip.isText() && !clip.freeze && clip.outMs > clip.media.durationMs))
            return tr("片段参数无效。\n%1").arg(clip.media.path);
        const auto start = clip.track ? clip.startMs : mainTime;
        if (!clip.track) mainTime += clip.duration();
        if (clip.isText()) continue;
        const QFileInfo source(clip.media.path);
        if (!output.isEmpty() && (source == dest || (!clip.lut.isEmpty() && QFileInfo(clip.lut) == dest)))
            return tr("导出路径不能覆盖原始素材。");
        const auto &track = p.tracks.at(clip.track);
        if (start >= o.endMs || start + clip.duration() <= o.startMs) continue;
        if ((!video || track.hidden || clip.isAudio()) &&
            (!audio || track.muted || !clip.media.hasAudio)) continue;
        if (!source.isFile())
            return tr("素材文件不存在。\n%1").arg(clip.media.path);
    }
    return {};
}

void Exporter::prepare()
{
    if (cancelled_) return complete(false, tr("导出已取消"));
    auto &o = options_;
    const auto duration = project_.duration();
    const bool inheritSize = !o.width && !o.height;
    if (!o.endMs) o.endMs = duration;
    if (!o.width) o.width = project_.width;
    if (!o.height) o.height = project_.height;
    if (!o.fps) o.fps = project_.fps;
    o.fps=normalizedFps(o.fps);
    if (!o.sequence && suffix_ == "png" && o.fps > 0 && o.startMs < duration)
        o.endMs = qMin(duration, o.startMs + qRound64(1000. / o.fps));
    if (project_.clips.isEmpty() || o.startMs < 0 || o.startMs >= o.endMs || o.endMs > duration ||
        o.width < 2 || o.height < 2 || o.width % 2 || o.height % 2 ||
        o.width > 8192 || o.height > 8192 || o.fps < 1 || o.fps > 120 ||
        o.videoKbps < 0 || o.videoKbps > 1000000 || o.audioKbps < 8 || o.audioKbps > 512 ||
        o.crf < 0 || o.crf > 51)
        return complete(false, tr("请检查导出范围、画布尺寸、帧率和码率。"));
    if (o.preview) {
        const double factor = inheritSize ? qMin(1., 960. / qMax(o.width, o.height)) : 1.;
        o.width = qMax(2, int(o.width * factor / 2) * 2);
        o.height = qMax(2, int(o.height * factor / 2) * 2);
        if(!hardware.contains(o.encoder)) o.encoder = "libx264";
        o.preset = "ultrafast";
        o.crf = 24;
        o.videoKbps = 0;
    }
    video_ = videoFormats.contains(suffix_);
    audio_ = suffix_ != "gif" && suffix_ != "png";
    const QFileInfo dest(output_);
    if ((!video_ && !audioFormats.contains(suffix_)) || dest.isSymLink() ||
        (dest.exists() && !dest.isFile()))
        return complete(false, tr("输出路径或文件格式无效。"));
    if(o.sequence && (suffix_!="png" || dest.exists()))
        return complete(false,tr("PNG 序列目标必须是不存在的 .png 文件夹。"));
    if(o.alpha && suffix_!="mov" && suffix_!="png")
        return complete(false,tr("透明通道仅支持 MOV 和 PNG。"));
    if(o.alpha && suffix_=="mov") o.encoder="qtrle";
    if (!audio_) o.encoder = o.sequence ? "pngseq" : suffix_;
    if(o.subtitles==ExportOptions::Embed && !QStringList{"mp4","mov","mkv","webm"}.contains(suffix_))
        return complete(false,tr("所选格式不支持内封字幕。"));
    if(!o.cover.isEmpty() && (!QStringList{"mp4","m4a","mp3"}.contains(suffix_) || !QFileInfo(o.cover).isFile()
        || !QStringList{"png","jpg","jpeg"}.contains(QFileInfo(o.cover).suffix().toLower())))
        return complete(false,tr("封面仅支持 MP4、M4A、MP3 中嵌入 PNG 或 JPEG 图片。"));
    if (suffix_ == "webm" && !o.encoder.contains("av1") && o.encoder != "libvpx-vp9")
        o.encoder = "libvpx-vp9";
    if (video_ && audio_ && !o.alpha && !software.contains(o.encoder) && !hardware.contains(o.encoder))
        return complete(false, tr("不支持所选编码器。"));
    const auto inputError = validateSources(project_, o, suffix_, output_);
    if (!inputError.isEmpty()) return complete(false, inputError);
    cuts_ = renderCuts(project_, o);
    const QStorageInfo disk(dest.absolutePath());
    const double seconds = (o.endMs - o.startMs) / 1000.;
    const double videoRate = !video_ ? 0 : o.videoKbps ? 1000. * o.videoKbps :
                             double(o.width) * o.height * o.fps * (audio_ ? .15 : 2.);
    const double soundRate = !audio_ ? 0 : suffix_ == "wav" || suffix_ == "flac" ? 1536000. : 1000. * o.audioKbps;
    double bytes = (videoRate + soundRate) * seconds / 8;
    if(o.sequence || o.alpha) bytes=double(o.width)*o.height*o.fps*seconds*4;
    if (cuts_.size() > 2) bytes += (videoRate + (audio_ ? 1536000 : 0)) * seconds / 8;
    if (disk.isValid() && disk.isReady() && disk.bytesAvailable() >= 0 && disk.bytesAvailable() < bytes)
        return complete(false, tr("目标磁盘空间不足，成片与临时文件预计需要 %1 MB。")
            .arg(qCeil(bytes / 1048576.)));
    work_ = std::make_unique<QTemporaryDir>(dest.dir().filePath(".lumacut-XXXXXX"));
    if (!work_->isValid())
        return complete(false, tr("无法在目标文件夹内创建临时文件，请检查写入权限。"));
    if(o.sequence && !QDir(work_->path()).mkdir("frames"))
        return complete(false,tr("无法创建序列文件夹。"));
    if(o.subtitles!=ExportOptions::Burn) {
        if(o.subtitles!=ExportOptions::Omit) {
            Project subtitles;
            for(auto c:std::as_const(project_.clips)) {
                if(c.track!=3 || !c.isText() || (c.fx.value("adjustment").toBool() || c.fx.contains("shape")) || project_.tracks.at(c.track).hidden) continue;
                const auto begin=qMax(c.startMs,o.startMs), end=qMin(c.startMs+c.duration(),o.endMs);
                if(begin>=end) continue;
                c.startMs=begin-o.startMs; c.inMs=0; c.outMs=end-begin; c.speed=1;
                subtitles.clips<<c;
            }
            QString error;
            if(!writeSrt(work_->filePath("subtitle.srt"),subtitles,error)) return complete(false,error);
        }
        for(auto &c:project_.clips)
            if(c.track==3 && c.isText() && !(c.fx.value("adjustment").toBool() || c.fx.contains("shape"))) c.caption.clear();
    }
    process_.setWorkingDirectory(work_->path());
    probing_ = video_ && hardware.contains(o.encoder);
    emit progress(0);
    runNext();
}

void Exporter::runNext()
{
    if (cancelled_) return complete(false, tr("导出已取消"));
    if(paused_) { waiting_=true;emit status(tr("已暂停，当前分段已保存"));return; }
    pending_.clear();
    errors_.clear();
    const auto &o = options_;
    if (probing_) {
        emit status(tr("正在检测硬件编码器 %1…").arg(o.encoder));
        process_.setArguments(probe(o.encoder, o.width, o.height, o.fps));
        process_.start();
        return;
    }
    const int parts = int(cuts_.size()) - 1;
    const bool joining = index_ == parts;
    const bool staging = parts > 1 && !joining && !o.sequence;
    QStringList args{"-nostdin", "-hide_banner", "-loglevel", "error", "-filter_complex_threads", "2",
                     "-abort_on", "empty_output_stream", "-progress", "pipe:1", "-nostats", "-y"};
    if (!joining) {
        QString error;
        if (!buildRenderGraph(project_, o, cuts_.at(index_), cuts_.at(index_ + 1),
                              work_->path(), video_, audio_, staging, args, error)) return complete(false, error);
        emit status(tr("正在渲染 %1 / %2").arg(index_ + 1).arg(parts));
    } else {
        emit status(tr("正在合并片段…"));
        QByteArray manifest = "ffconcat version 1.0\n";
        for (int i = 0; i < parts; ++i)
            manifest += "file " + partName(i, o.encoder, video_).toUtf8() + "\nduration " +
                        QByteArray::number((cuts_[i + 1] - cuts_[i]) / double(o.fps), 'f', 9) + "\n";
        QFile list(work_->filePath("parts.ffconcat"));
        if (!list.open(QIODevice::WriteOnly) || list.write(manifest) != manifest.size() || !list.flush())
            return complete(false, tr("无法写入临时文件，请检查可用磁盘空间。"));
        args << "-f" << "concat" << "-safe" << "1" << "-i" << "parts.ffconcat";
        if (video_) args << "-map" << "0:v:0";
        if (audio_) args << "-map" << "0:a:0";
    }
    args << "-map_metadata" << "-1" << "-map_chapters" << "-1";
    if(!staging && !o.sequence && suffix_!="png" && suffix_!="gif") {
        if(!o.title.isEmpty()) args<<"-metadata"<<"title="+o.title;
        if(!o.author.isEmpty()) args<<"-metadata"<<"artist="+o.author;
    }
    const auto file = o.sequence ? "frames/frame-%08d.png" : staging ? partName(index_, o.encoder, video_) : "movie." + suffix_;
    if (video_) {
        if (o.sequence) {
            args<<"-start_number"<<QString::number(cuts_[index_]+1)<<"-c:v"<<"png"<<"-pix_fmt"<<(o.alpha?"rgba":"rgb24");
        } else if (suffix_ == "png") {
            args << "-frames:v" << "1" << "-c:v" << "png" << "-update" << "1";
        } else if (!audio_) {
            if (staging) args << "-c:v" << "ffv1";
            else {
                // Per-frame palettes keep memory bounded on long animations.
                if (joining) args << "-vf" << "split[a][b];[a]palettegen=stats_mode=single[p];"
                                               "[b][p]paletteuse=new=1:dither=bayer";
                args << "-c:v" << "gif" << "-loop" << "0";
            }
        } else if (joining) args << "-c:v" << "copy";
        else if(o.alpha) args<<"-c:v"<<"qtrle"<<"-pix_fmt"<<"argb";
        else videoOptions(args, o);
        if (file.endsWith(".mov") || file.endsWith(".mp4")) {
            args << "-video_track_timescale" << QString::number(ffmpegRate(o.fps).contains("/")?qRound(o.fps * 1001):qRound(o.fps * 1000));
            if (o.encoder.startsWith("hevc") || o.encoder == "libx265") args << "-tag:v" << "hvc1";
        }
    }
    if (audio_) {
        if (staging) args << "-c:a" << "pcm_s16le";
        else audioOptions(args, suffix_, o.audioKbps);
    }
    if (!staging && (suffix_ == "mp4" || suffix_ == "mov" || suffix_ == "m4a"))
        args << "-movflags" << "+faststart";
    args << file;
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
        if (!line.startsWith("out_time_us=") || cuts_.isEmpty()) continue;
        const auto elapsed = qMax<qint64>(0, line.mid(12).toLongLong());
        const double fraction = elapsed * .000001 * options_.fps / cuts_.last();
        int pct = 95 + int(5 * fraction);
        if (index_ + 1 < cuts_.size()) {
            const double done = double(cuts_[index_]) / cuts_.last() + fraction;
            pct = int((cuts_.size() == 2 ? 100 : 95) * done);
        }
        emit progress(qBound(0, pct, 99));
    }
}

bool Exporter::trySoftware()
{
    auto &encoder = options_.encoder;
    if (!options_.fallback || !video_ || !hardware.contains(encoder)) return false;
    const auto old = encoder;
    encoder = old.startsWith("hevc") ? "libx265" : old.startsWith("av1") ? "libaom-av1" : "libx264";
    fallbackMessage_ = tr("%1 不可用，已改用 %2。").arg(old, encoder);
    emit status(fallbackMessage_);
    // Restart even the successful earlier parts. Mixing encoder bitstreams
    // would make the concatenated video unreadable at the recovery point.
    index_ = 0;
    probing_ = false;
    emit progress(0);
    return true;
}

void Exporter::processFinished(int code, QProcess::ExitStatus statusCode)
{
    if (cancelled_) return complete(false, tr("导出已取消"));
    if (code != 0 || statusCode != QProcess::NormalExit) {
        const auto detail = QString::fromUtf8(errors_ + process_.readAllStandardError()).trimmed();
        if (!muxing_ && !inspecting_ && !probing_ && options_.hardwareDecode && index_+1<cuts_.size()) {
            options_.hardwareDecode=false;
            emit status(tr("硬件解码未完成，正在使用软件解码重试当前分段…"));
            return QTimer::singleShot(0,this,&Exporter::runNext);
        }
        if (!muxing_ && !inspecting_ && index_ + 1 < cuts_.size() && trySoftware())
            return QTimer::singleShot(0, this, &Exporter::runNext);
        return complete(false, tr("导出失败。%1\n%2").arg(fallbackMessage_, detail));
    }
    if(inspecting_) {
        const auto text=QString::fromUtf8(errors_+process_.readAllStandardError());
        for(const auto &line:text.split('\n'))
            if(line.contains("black_start:") || line.contains("silence_end:") || line.contains("freeze_start:"))
                inspection_+="\n"+line.section(']',1).trimmed();
        if(inspection_.isEmpty()) inspection_="\n未检测到持续黑帧、静音或停帧";
        return publishResult();
    }
    if (probing_) {
        probing_ = false;
        return QTimer::singleShot(0, this, &Exporter::runNext);
    }
    if (cuts_.size() > 2 && index_ + 1 < cuts_.size() && (!options_.sequence || index_+2<cuts_.size())) {
        ++index_;
        return QTimer::singleShot(0, this, &Exporter::runNext);
    }
    const auto &o=options_;
    if(!muxing_ && (o.subtitles==ExportOptions::Embed || !o.cover.isEmpty())) {
        muxing_=true;
        emit status(tr("正在封装字幕和封面…"));
        QStringList args{"-nostdin","-v","error","-y","-i","movie."+suffix_};
        if(o.subtitles==ExportOptions::Embed) args<<"-i"<<"subtitle.srt";
        if(!o.cover.isEmpty()) args<<"-protocol_whitelist"<<"file,pipe"<<"-i"<<QFileInfo(o.cover).absoluteFilePath();
        args<<"-map"<<"0"<<"-c"<<"copy";
        if(o.subtitles==ExportOptions::Embed)
            args<<"-map"<<"1:s:0"<<"-c:s"<<(suffix_=="mkv"?"srt":suffix_=="webm"?"webvtt":"mov_text");
        if(!o.cover.isEmpty())
            args<<"-map"<<(o.subtitles==ExportOptions::Embed?"2:v:0":"1:v:0")
                <<(video_?"-disposition:v:1":"-disposition:v:0")<<"attached_pic";
        if(suffix_=="mp4" || suffix_=="m4a") args<<"-movflags"<<"+faststart";
        args<<"tagged."+suffix_;
        errors_.clear(); process_.setArguments(args); process_.start(); return;
    }
    if(o.inspect && !o.sequence && suffix_!="png") {
        inspecting_=true;
        emit status(tr("发布前检查黑帧、静音和停帧…"));
        QStringList args{"-nostdin","-hide_banner","-nostats","-i",(muxing_?"tagged.":"movie.")+suffix_};
        if(video_) args<<"-map"<<"0:V:0"<<"-vf"<<"blackdetect=d=0.5:pix_th=0.10,freezedetect=d=2:n=-60dB";
        if(audio_) args<<"-map"<<"0:a:0"<<"-af"<<"silencedetect=n=-50dB:d=1";
        args<<"-f"<<"null"<<"-";
        errors_.clear(); process_.setArguments(args); process_.start(); return;
    }
    publishResult();
}

void Exporter::publishResult()
{
    const auto result=work_->filePath(options_.sequence?"frames":(muxing_?"tagged.":"movie.")+suffix_);
    const auto info=QFileInfo(output_);
    const auto sidecar=info.absoluteDir().filePath(info.completeBaseName()+".srt");
    const bool external=options_.subtitles==ExportOptions::External;
    if(external && !QFile::rename(work_->filePath("subtitle.srt"),sidecar))
        return complete(false,tr("字幕文件已存在或不可写，未导出。"));
    const bool ok=options_.sequence
        ? QFileInfo::exists(result+"/frame-00000001.png") && QDir().rename(result,output_)
        : QFileInfo(result).size()>0 && publish(result,output_);
    if(!ok) {
        if(external) QFile::rename(sidecar,work_->filePath("subtitle.srt"));
        return complete(false,tr("无法写入目标文件，请检查文件是否被占用或磁盘空间是否充足。"));
    }
    emit progress(100);
    complete(true,fallbackMessage_+tr("已导出至\n%1").arg(QDir::toNativeSeparators(output_))+inspection_);
}

void Exporter::pauseBetweenParts(bool paused)
{
    paused_=paused;
    if(waiting_ && !paused) {
        waiting_=false;
        QTimer::singleShot(0,this,&Exporter::runNext);
    }
}

void Exporter::cancel()
{
    if (!running_) return;
    cancelled_ = true;
    pauseBetweenParts(false);
    if (process_.state() == QProcess::Running) process_.kill();
}

void Exporter::complete(bool success, const QString &message)
{
    work_.reset();
    project_ = {};
    cuts_.clear();
    running_ = false;
    emit finished(success, message);
}
