#include "Preview.h"

#include <QAudioOutput>
#include <QFileInfo>
#include <QGraphicsPixmapItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsVideoItem>
#include <QGraphicsView>
#include <QLabel>
#include <QMediaPlayer>
#include <QPushButton>
#include <QResizeEvent>
#include <QUrl>
#include <QVBoxLayout>

Preview::Preview(QWidget *parent) : QWidget(parent) {
    setMinimumSize(200, 128);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    player_ = new QMediaPlayer(this);
    audio_ = new QAudioOutput(this);
    player_->setAudioOutput(audio_);

    // All layers share export coordinates. Resizing only changes the view transform.
    auto *scene = new QGraphicsScene(this);
    scene->setItemIndexMethod(QGraphicsScene::NoIndex);
    view_ = new QGraphicsView(scene, this);
    view_->setFrameShape(QFrame::NoFrame);
    view_->setBackgroundBrush(QColor("#101115"));
    view_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view_->setFocusPolicy(Qt::NoFocus);
    view_->setInteractive(false);
    view_->setAcceptDrops(false);
    view_->viewport()->setAcceptDrops(false);
    canvas_ = scene->addRect(QRectF(), QPen(Qt::NoPen), QBrush(Qt::black));
    video_ = new QGraphicsVideoItem;
    video_->setAspectRatioMode(Qt::KeepAspectRatio);
    scene->addItem(video_);
    player_->setVideoOutput(video_);
    caption_ = scene->addPixmap(QPixmap());
    caption_->setTransformationMode(Qt::SmoothTransformation);
    caption_->setShapeMode(QGraphicsPixmapItem::BoundingRectShape);

    empty_ = new QWidget(this);
    empty_->setObjectName("emptyPreview");
    empty_->setAttribute(Qt::WA_StyledBackground);
    empty_->setStyleSheet(
        "#emptyPreview { background: #101115; }"
        "#emptyPreview QLabel { color: #949aa9; border: none; background: transparent; }"
        "#emptyPreview QPushButton { background: #62ebc6; color: #10211e;"
        "font-weight: 600; border: none; border-radius: 7px; padding: 9px 22px; }"
        "#emptyPreview QPushButton:hover { background: #83f1d4; }"
        "#emptyPreview QPushButton:pressed { background: #48c9a6; }");
    auto *layout = new QVBoxLayout(empty_);
    layout->setSpacing(12);
    auto *button = new QPushButton(tr("＋  导入视频"), empty_);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::NoFocus);
    connect(button, &QPushButton::clicked, this, &Preview::importRequested);
    layout->addStretch();
    layout->addWidget(button, 0, Qt::AlignHCenter);
    layout->addWidget(new QLabel(tr("或将视频文件拖到这里"), empty_), 0, Qt::AlignHCenter);
    layout->addStretch();

    notice_ = new QLabel(this);
    notice_->setAlignment(Qt::AlignCenter);
    notice_->setWordWrap(true);
    notice_->setTextFormat(Qt::PlainText);
    notice_->setStyleSheet("background: #101115; color: #bcc1cb; padding: 16px;");
    notice_->hide();
    view_->hide();

    // The decoder is the master clock. This timer only samples it for the UI
    // and for cuts, so pausing, stalls and speed changes cannot drift over time.
    clock_.setTimerType(Qt::PreciseTimer);
    clock_.setInterval(16);
    connect(&clock_, &QTimer::timeout, this, &Preview::tick);
    scrub_.setSingleShot(true);
    scrub_.setInterval(24);
    connect(&scrub_, &QTimer::timeout, this, &Preview::cue);
    resume_.setSingleShot(true);
    resume_.setInterval(85);
    connect(&resume_, &QTimer::timeout, this, &Preview::playIfReady);
    // Re-read the current status after source changes instead of handling
    // obsolete callbacks from an earlier drag position.
    connect(player_, &QMediaPlayer::mediaStatusChanged, this, &Preview::mediaChanged,
            Qt::QueuedConnection);
    connect(player_, &QMediaPlayer::errorOccurred, this, &Preview::mediaChanged,
            Qt::QueuedConnection);
}

void Preview::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    view_->setGeometry(rect());
    empty_->setGeometry(rect());
    notice_->setGeometry(rect());
    fitCanvas();
}

void Preview::fitCanvas() {
    const double scale = qMin(double(width()) / project_.width,
                              double(height()) / project_.height);
    view_->setTransform(QTransform::fromScale(scale, scale));
}

void Preview::setProject(const Project &project, qint64 positionMs) {
    pause();
    scrub_.stop();
    const bool resized = project.width != project_.width || project.height != project_.height;
    project_ = project;
    duration_ = project_.duration();
    index_ = -1;
    const bool empty = project_.clips.isEmpty();
    empty_->setVisible(empty);
    view_->setVisible(!empty);
    notice_->hide();
    if (resized || empty) {
        captionText_.clear();
        caption_->setPixmap(QPixmap());
    }
    setCursorTime(positionMs);
    if (empty) {
        failed_ = loading_ = false;
        player_->setSource(QUrl());
        return;
    }
    const QRectF bounds(0, 0, project.width, project.height);
    view_->scene()->setSceneRect(bounds);
    canvas_->setRect(bounds);
    video_->setSize(bounds.size());
    fitCanvas();
    cue();
}

void Preview::setCursorTime(qint64 ms) {
    const qint64 next = qBound<qint64>(0, ms, duration_);
    if (next == position_) return;
    position_ = next;
    emit positionChanged(position_);
}

void Preview::selectClip(int index) {
    if (index == index_) return;
    if (index_ >= 0 && index == index_ + 1)
        clipStart_ += project_.clips.at(index_).duration();
    else
        clipStart_ = project_.startOf(index);
    index_ = index;
    const Clip &clip = project_.clips.at(index);
    audio_->setVolume(float(clip.volume));
    if (captionText_ != clip.caption) {
        captionText_ = clip.caption;
        caption_->setPixmap(QPixmap::fromImage(
            captionImage(captionText_, QSize(project_.width, project_.height))));
    }
}

void Preview::seek(qint64 ms) {
    if (project_.clips.isEmpty()) return;
    if (ms >= duration_) pause();
    if (playing_) {
        if (player_->isPlaying()) player_->pause();
        resume_.start();
    }
    setCursorTime(ms);
    // Coalesce mouse moves without starving previews during a long drag.
    if (!scrub_.isActive()) scrub_.start();
}

void Preview::cue() {
    if (project_.clips.isEmpty()) return;
    selectClip(project_.indexAt(position_));
    const Clip &clip = project_.clips.at(index_);
    const QUrl url = QUrl::fromLocalFile(clip.media.path);
    if (failed_ || player_->source() != url) {
        loading_ = true;
        failed_ = false;
        notice_->hide();
        video_->hide();
        caption_->hide();
        if (player_->source() == url) player_->setSource(QUrl());
        player_->setSource(url);
        return;
    }
    if (loading_) return;

    qint64 sourceMs = clip.inMs + qRound64((position_ - clipStart_) * clip.speed);
    // Keep a drawable frame on screen at the exclusive end of the last clip.
    if (position_ == duration_) sourceMs = clip.outMs - qMax(1, 1000 / project_.fps);
    sourceMs = qBound(clip.inMs, sourceMs, clip.outMs - 1);
    player_->setPlaybackRate(clip.speed);
    if (player_->playbackState() == QMediaPlayer::StoppedState) player_->pause();
    player_->setPosition(sourceMs);
    video_->show();
    caption_->show();
    playIfReady();
}

void Preview::mediaChanged() {
    if (index_ < 0 || failed_) return;
    const auto status = player_->mediaStatus();
    if (status == QMediaPlayer::InvalidMedia || player_->error() != QMediaPlayer::NoError) {
        loading_ = false;
        failed_ = true;
        pause();
        const QString message = tr("无法预览 %1\n%2")
            .arg(QFileInfo(player_->source().toLocalFile()).fileName(), player_->errorString());
        notice_->setText(message);
        notice_->show();
        emit errorOccurred(message);
    } else if (loading_ && (status == QMediaPlayer::LoadedMedia ||
                            status == QMediaPlayer::BufferedMedia ||
                            status == QMediaPlayer::BufferingMedia)) {
        loading_ = false;
        if (!scrub_.isActive()) cue();
    }
}

void Preview::playIfReady() {
    if (playing_ && !loading_ && !failed_ && !scrub_.isActive() && !resume_.isActive())
        player_->play();
}

void Preview::togglePlayback() {
    if (playing_) {
        pause();
        return;
    }
    if (project_.clips.isEmpty()) return;
    scrub_.stop();
    if (position_ >= duration_) setCursorTime(0);
    playing_ = true;
    emit playingChanged(true);
    clock_.start();
    cue();
}

void Preview::pause() {
    clock_.stop();
    resume_.stop();
    if (player_->isPlaying()) player_->pause();
    if (!playing_) return;
    playing_ = false;
    emit playingChanged(false);
}

void Preview::tick() {
    if (index_ < 0 || loading_ || failed_ || scrub_.isActive() || resume_.isActive()) return;
    const qint64 sourceMs = player_->position();
    const bool ended = player_->mediaStatus() == QMediaPlayer::EndOfMedia;
    while (true) {
        const Clip &clip = project_.clips.at(index_);
        if (!ended && sourceMs < clip.outMs) {
            const qint64 offset = qRound64((sourceMs - clip.inMs) / clip.speed);
            const qint64 ms = clipStart_ + qMin(offset, clip.duration() - 1);
            if (ms > position_) setCursorTime(ms);
            return;
        }
        if (index_ + 1 >= project_.clips.size()) {
            pause();
            setCursorTime(duration_);
            cue();
            return;
        }
        const Clip &next = project_.clips.at(index_ + 1);
        setCursorTime(clipStart_ + clip.duration());
        if (ended || next.media.path != clip.media.path || next.inMs != clip.outMs) {
            if (player_->isPlaying()) player_->pause();
            cue();
            return;
        }
        // A split by itself needs no seek or decoder restart.
        selectClip(index_ + 1);
        player_->setPlaybackRate(next.speed);
    }
}
