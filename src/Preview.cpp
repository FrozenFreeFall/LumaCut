#include "Preview.h"
#include "Exporter.h"
#include "MediaReader.h"
#include <QMouseEvent>
#include <QWheelEvent>
#include <QFile>
#include <QDir>
#include <QSettings>
#include <QOpenGLWidget>
#include <QOpenGLContext>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QLineF>
#include <QPainter>
#include <QFrame>
#include <cmath>
#include <utility>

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

class LayerGuides final : public QWidget {
public:
    explicit LayerGuides(QWidget *parent):QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        hide();
    }
    QRectF canvas,box;
    QPointF offset;
    double angle=0,scale=1,delta=0;
    bool active=false, crop=false;
    QTransform transform() const {
        QTransform t;
        t.translate(box.center().x()+offset.x(),box.center().y()+offset.y());
        t.rotate(angle+delta);
        t.scale(scale,scale);
        return t;
    }
    QRectF local() const {return QRectF(-box.width()/2,-box.height()/2,box.width(),box.height());}
    QVector<QPointF> points() const {
        const auto r=local();
        return {r.topLeft(),r.topRight(),r.bottomRight(),r.bottomLeft(),
                {0,r.top()+18},{r.left(),0},{0,r.top()},{r.right(),0},{0,r.bottom()}};
    }
    int hit(QPointF pt) const {
        if (!isVisible()) return -1;
        auto p=points();
        for (int i=0;i<(crop?9:5);++i) if (QLineF(pt,transform().map(p[i])).length()<9) return i;
        return -1;
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (active) {
            p.setPen(QPen(QColor(255,255,255,155),1,Qt::DashLine));
            p.drawRect(canvas.adjusted(canvas.width()*.05,canvas.height()*.05,-canvas.width()*.05,-canvas.height()*.05));
            p.drawLine(QPointF(canvas.center().x(),canvas.top()),QPointF(canvas.center().x(),canvas.bottom()));
            p.drawLine(QPointF(canvas.left(),canvas.center().y()),QPointF(canvas.right(),canvas.center().y()));
        }
        p.setTransform(transform());
        const QColor accent("#62ebc6");
        p.setPen(QPen(accent,1./scale));
        auto r=local();
        p.drawRect(r);
        auto handles=points();
        p.drawLine(QPointF(0,r.top()),handles.at(4));
        for (int i=0;i<(crop?9:5);++i) {
            const auto v=handles.at(i);
            const double radius=(i==4?5.:3.8)/scale;
            p.setBrush(i>4?QColor("#ffbe73"):accent);
            if (i==4) p.drawEllipse(v,radius,radius);
            else p.drawRect(QRectF(v.x()-radius,v.y()-radius,radius*2,radius*2));
        }
    }
};
bool Preview::isRendering() const { return renderer_->isRunning(); }
void Preview::selectLayer(int index) {
    layer_=index;
    layerStart_=composition_.startOf(index);
    updateGuides();
}
void Preview::updateGuides() {
    if (!guides_ || dragging_) return;
    guides_->hide();
    if (layer_<0 || layer_>=composition_.clips.size() || playing_ || !duration_ || notice_->isVisible()) return;
    const auto &c=composition_.clips.at(layer_);
    const auto local=position_-layerStart_;
    const auto &track=composition_.tracks.at(c.track);
    if (track.hidden || track.locked || c.isAudio() || local<0 || local>=c.duration() || c.fx.value("adjustment").toBool()) return;
    const auto key=c.at(local);
    const auto rect=view_->mapFromScene(canvas_->rect()).boundingRect();
    if (rect.width()<2 || rect.height()<2) return;
    const double w=c.isText()?composition_.width:c.media.width*(1-c.cropLeft-c.cropRight);
    const double h=c.isText()?composition_.height:c.media.height*(1-c.cropTop-c.cropBottom);
    const double ratio=key.scale*qMin(rect.width()/qMax(1.,w),rect.height()/qMax(1.,h));
    auto &g=*guides_;
    g.canvas=rect;
    g.box=QRectF(0,0,w*ratio,h*ratio);
    g.box.moveCenter(QPointF(rect.center())+QPointF(key.x*rect.width(),key.y*rect.height()));
    g.angle=key.rotation;
    g.delta=0;g.scale=1;g.offset={};g.active=false;g.crop=!c.isText();
    g.setGeometry(view_->viewport()->rect());
    g.raise();g.show();g.update();
}
void Preview::clearSegments() {
    keys_.clear();
    setProject(composition_,position_,divisor_);
}

Preview::Preview(QWidget *parent) : QWidget(parent) {
    setMinimumSize(200, 128);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    player_ = new QMediaPlayer(this);
    warm_=new QMediaPlayer(this);
    renderer_=new Exporter(this);
    idle_.setSingleShot(true);
    connect(&idle_,&QTimer::timeout,this,[this]{
        if (composed_ && !renderer_->isRunning() && !failed_ && QSettings().value("preload",true).toBool()) requestSegment(true);
    });
    renderDelay_.setSingleShot(true);
    connect(&renderDelay_,&QTimer::timeout,this,[this]{requestSegment();});
    connect(renderer_,&Exporter::progress,this,[this](int pct){
        if (renderRevision_==revision_ && rendering_==segmentAt(position_) && composed_)
            notice_->setText(tr("正在合成预览  %1%").arg(pct));
    });
    connect(renderer_,&Exporter::finished,this,[this](bool ok,const QString &info){
        const bool current=renderRevision_==revision_ && composed_;
        if (current && ok) {
            segments_.insert(rendering_,pendingPath_);
            keys_[rendering_]=composition_.previewKey(rendering_,qMin(duration_,rendering_+5000));
        }
        else if (ok) QFile::remove(pendingPath_);
        if (!composed_) return;
        if (current && rendering_==segmentAt(position_)) {
            if (ok) activateSegment();
            else {
                failed_=true;
                pause();
                notice_->setText(tr("预览合成失败，检查素材或 FFmpeg 后重试"));
                notice_->show();
                emit errorOccurred(info);
            }
        } else if (!segments_.contains(segmentAt(position_))) renderDelay_.start(40);
    });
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
    // Only compose through OpenGL when the actual windowing backend can
    // make a context current. FFmpeg handles multi-track filters separately.
    if (QSettings().value("gpuViewport",false).toBool() && QGuiApplication::platformName()=="windows") {
        QOpenGLContext probe;
        if (probe.create()) {
            QOffscreenSurface surface;
            surface.setFormat(probe.format());
            surface.create();
            if (surface.isValid() && probe.makeCurrent(&surface)) {
                probe.doneCurrent();
                auto *viewport=new QOpenGLWidget;
                viewport->setFormat(probe.format());
                view_->setViewport(viewport);
                view_->setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
            } else qWarning("OpenGL surface unavailable, using raster preview");
        } else qWarning("OpenGL context unavailable, using raster preview");
    }
    view_->viewport()->setAcceptDrops(false);
    view_->viewport()->installEventFilter(this);
    guides_=new LayerGuides(view_->viewport());
    connect(this,&Preview::playingChanged,this,[this]{updateGuides();});
    view_->setToolTip("拖动移动 · 四角缩放 · 圆点旋转 · 橙色边柄裁剪 · Alt 取消吸附");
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
    auto *button = new QPushButton(tr("＋  导入素材"), empty_);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::NoFocus);
    connect(button, &QPushButton::clicked, this, &Preview::importRequested);
    layout->addStretch();
    layout->addWidget(button, 0, Qt::AlignHCenter);
    layout->addWidget(new QLabel(tr("或将视频、图片、音频拖到这里"), empty_), 0, Qt::AlignHCenter);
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
    updateGuides();
}

void Preview::setProject(const Project &source,qint64 positionMs,int divisor) {
    pause();
    renderDelay_.stop();
    scrub_.stop();
    idle_.stop();
    ++revision_;
    if (renderer_->isRunning()) renderer_->cancel();
    if (composed_) { player_->setSource({}); failed_=loading_=false; }
    warm_->setSource({});
    const int previousDivisor=divisor_;
    activeStart_=-1;
    divisor_=qMax(1,divisor);
    composition_=source;
    if (divisor_>1) for (auto &c : composition_.clips) {
        const QString proxy=proxyPath(c.media,divisor_);
        if (!proxy.isEmpty()) c.media.path=proxy;
    }
    composed_=!source.clips.isEmpty() && source.complex();
    const auto length=source.duration();
    for (auto it=segments_.begin();it!=segments_.end();) {
        const auto at=it.key();
        if (!composed_ || divisor_!=previousDivisor || at>=length || !QFileInfo::exists(it.value()) ||
            keys_.value(at)!=composition_.previewKey(at,qMin(length,at+5000))) {
            keys_.remove(at);
            QFile::remove(it.value());
            it=segments_.erase(it);
        } else ++it;
    }
    if (layer_>=0) layerStart_=source.startOf(layer_);
    guides_->hide();
    if (composed_) {
        index_=-1;
        project_={};
        project_.width=source.width; project_.height=source.height;
        project_.fps=source.fps;
        duration_=source.duration();
        setCursorTime(positionMs);
        empty_->hide();
        view_->show();
        captionText_.clear();
        caption_->setPixmap({});
        failed_=false;
        loading_=true;
        player_->setSource({});
        if (segments_.contains(segmentAt(position_))) { activateSegment();return; }
        notice_->setText(tr("正在准备多轨预览…"));
        notice_->show();
        renderDelay_.start(160);
        return;
    }
    const auto &project=composition_;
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
    if (!playing_) updateGuides();
}

void Preview::selectClip(int index) {
    if (index == index_) return;
    if (index_ >= 0 && index == index_ + 1)
        clipStart_ += project_.clips.at(index_).duration();
    else
        clipStart_ = project_.startOf(index);
    if (composed_) clipStart_=activeStart_;
    index_ = index;
    const Clip &clip = project_.clips.at(index);
    audio_->setVolume(float(clip.volume));
    if (!clip.caption.isEmpty() || !captionText_.isEmpty()) {
        captionText_ = clip.caption;
        caption_->setPixmap(QPixmap::fromImage(
            captionImage(clip, QSize(project_.width, project_.height))));
    }
}

void Preview::seek(qint64 ms) {
    if (!duration_) return;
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
    if (composed_ && (activeStart_!=segmentAt(position_) || (index_<0 && loading_))) {
        requestSegment();return;
    }
    if (project_.clips.isEmpty()) return;
    selectClip(composed_?0:project_.indexAt(position_));
    const Clip &clip = project_.clips.at(index_);
    const QUrl url = QUrl::fromLocalFile(clip.media.path);
    // Reuse the prepared decoder on a cross-file cut.
    if (!composed_ && player_->source()!=url && warm_->source()==url &&
        warm_->mediaStatus()==QMediaPlayer::LoadedMedia) {
        player_->disconnect(this);
        player_->setAudioOutput(nullptr);
        player_->setVideoOutput(nullptr);
        std::swap(player_,warm_);
        player_->setAudioOutput(audio_);
        player_->setVideoOutput(video_);
        connect(player_,&QMediaPlayer::mediaStatusChanged,this,&Preview::mediaChanged,Qt::QueuedConnection);
        connect(player_,&QMediaPlayer::errorOccurred,this,&Preview::mediaChanged,Qt::QueuedConnection);
        loading_=failed_=false;
        notice_->hide();
    }
    preload(index_);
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
    updateGuides();
    if (composed_ && playing_) requestSegment(true);
    else if (composed_) idle_.start(650);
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
    if (!duration_) return;
    scrub_.stop();
    if (composition_.loop && composition_.rangeOut>composition_.rangeIn && composition_.rangeIn<duration_ &&
        (position_<composition_.rangeIn || position_>=qMin(composition_.rangeOut,duration_)))
        setCursorTime(composition_.rangeIn);
    else if (position_>=duration_) setCursorTime(0);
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
    const qint64 stop=composition_.rangeOut>composition_.rangeIn ? qMin(composition_.rangeOut,duration_) : duration_;
    if (composition_.loop && stop>composition_.rangeIn) {
        const auto &c=project_.clips.at(index_);
        if (clipStart_+qRound64((sourceMs-c.inMs)/c.speed)>=stop || (ended && clipStart_+c.duration()>=stop))
            return loopBack();
    }
    if (composed_ && (ended || sourceMs>=activeEnd_-activeStart_) && activeEnd_<duration_) {
        setCursorTime(activeEnd_);
        requestSegment();
        return;
    }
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

Preview::~Preview() {
    renderer_->disconnect(this);
    delete renderer_;
    player_->disconnect(this);
    player_->setSource({});
    warm_->setSource({});
}

qint64 Preview::segmentAt(qint64 position) const {
    return qMax<qint64>(0,qMin(position,duration_-1))/5000*5000;
}
void Preview::requestSegment(bool ahead) {
    if (!composed_) return;
    const auto begin=segmentAt(position_)+(ahead?5000:0);
    if (begin>=duration_) return;
    if (segments_.contains(begin)) {
        if (!ahead) activateSegment();
        return;
    }
    if (!ahead) {
        if (player_->isPlaying()) player_->pause();
        index_=-1;
        failed_=false;
        loading_=true;
        notice_->setText(tr("正在合成多轨预览…"));
        notice_->show();
    }
    if (renderer_->isRunning()) {
        if (!ahead && (rendering_!=begin || revision_!=renderRevision_)) renderer_->cancel();
        return;
    }
    // Bound disk use and the amount of invalidation work after an edit.
    while(segments_.size()>=24) {
        auto farthest=segments_.end();
        for(auto it=segments_.begin();it!=segments_.end();++it) {
            if(it.key()==activeStart_) continue;
            if(farthest==segments_.end() || qAbs(it.key()-begin)>qAbs(farthest.key()-begin)) farthest=it;
        }
        if(farthest==segments_.end()) break;
        keys_.remove(farthest.key());
        QFile::remove(farthest.value());
        segments_.erase(farthest);
    }
    if (!temp_.isValid()) {
        pause();
        notice_->setText("无法创建预览缓存目录");
        return;
    }
    pendingPath_=temp_.filePath(QString("%1-%2.mp4").arg(revision_).arg(begin));
    renderRevision_=revision_;
    rendering_=begin;
    ExportOptions o;
    o.width=qMax(2,composition_.width/divisor_/2*2);
    o.height=qMax(2,composition_.height/divisor_/2*2);
    o.startMs=begin;
    o.endMs=qMin(begin+5000,duration_);
    o.preset="ultrafast";
    o.crf=25;
    o.preview=true;
    o.encoder=QSettings().value("previewEncoder","libx264").toString();
    o.fallback=true;
    renderer_->start(composition_,pendingPath_,toolPath("ffmpeg"),o);
}

void Preview::activateSegment() {
    const auto begin=segmentAt(position_);
    if (!segments_.contains(begin)) return;
    activeStart_=begin;
    activeEnd_=qMin(begin+5000,duration_);
    for (auto it=segments_.begin();it!=segments_.end();) {
        if (qAbs(it.key()-begin)>10000) {
            QFile::remove(it.value());
            keys_.remove(it.key());
            it=segments_.erase(it);
        } else ++it;
    }
    Clip view;
    view.media={segments_.value(begin),activeEnd_-begin,project_.width,project_.height,true};
    view.outMs=view.media.durationMs;
    project_.clips={view};
    index_=-1;
    loading_=failed_=false;
    notice_->hide();
    const QRectF bounds(0,0,project_.width,project_.height);
    view_->scene()->setSceneRect(bounds);
    canvas_->setRect(bounds);
    video_->setSize(bounds.size());
    fitCanvas();
    cue();
}

void Preview::loopBack() {
    if (player_->isPlaying()) player_->pause();
    setCursorTime(composition_.rangeIn);
    cue();
}

void Preview::preload(int index) {
    if (composed_) return;
    if (index+1>=project_.clips.size()) {
        if (!warm_->source().isEmpty()) warm_->setSource({});
        return;
    }
    const auto &path=project_.clips.at(index+1).media.path;
    if (path!=project_.clips.at(index).media.path && warm_->source()!=QUrl::fromLocalFile(path) && QFileInfo::exists(path))
        warm_->setSource(QUrl::fromLocalFile(path));
}

bool Preview::eventFilter(QObject *object,QEvent *event) {
    if (object==view_->viewport() && duration_>0) {
        if (event->type()==QEvent::MouseButtonPress) {
            auto *e=static_cast<QMouseEvent *>(event);
            if (e->button()==Qt::LeftButton) {
                pause();dragging_=true;origin_=e->position();
                handle_=guides_->hit(origin_);
                guides_->active=true;guides_->update();
                view_->viewport()->setCursor(Qt::ClosedHandCursor);
                return true;
            }
        } else if ((event->type()==QEvent::MouseMove || event->type()==QEvent::MouseButtonRelease) && dragging_) {
            auto *e=static_cast<QMouseEvent *>(event);
            auto &g=*guides_;
            const auto d=e->position()-origin_;
            const auto size=view_->transform().mapRect(canvas_->rect()).size();
            const auto center=g.box.center();
            double crop=0;
            if (handle_<0) {
                g.offset=d;
                if (!e->modifiers().testFlag(Qt::AltModifier) && g.isVisible()) {
                    const auto a=g.box.translated(d),b=g.canvas;
                    for (double x:{b.center().x()-a.center().x(),b.left()-a.left(),b.right()-a.right()})
                        if (qAbs(x)<6) {g.offset.rx()+=x;break;}
                    for (double y:{b.center().y()-a.center().y(),b.top()-a.top(),b.bottom()-a.bottom()})
                        if (qAbs(y)<6) {g.offset.ry()+=y;break;}
                }
            } else if (handle_<4) {
                g.scale=qBound(.01,QLineF(center,e->position()).length()/qMax(1.,QLineF(center,origin_).length()),100.);
            } else if (handle_==4) {
                g.delta=std::remainder(QLineF(center,origin_).angle()-QLineF(center,e->position()).angle(),360.);
            } else {
                const auto local=QTransform().rotate(-g.angle).map(d);
                crop=(handle_%2?local.x()/qMax(1.,g.box.width()):local.y()/qMax(1.,g.box.height()))*(handle_>=7?-1:1);
            }
            g.update();
            if (event->type()==QEvent::MouseButtonRelease) {
                dragging_=false;
                view_->viewport()->unsetCursor();
                if (d.manhattanLength()>2 && !size.isEmpty()) {
                    if (handle_>=5) emit cropRequested(handle_-5,crop);
                    else emit transformRequested(g.offset.x()/size.width(),g.offset.y()/size.height(),g.scale,g.delta);
                }
                updateGuides();
            }
            return true;
        } else if (event->type()==QEvent::Wheel) {
            auto *e=static_cast<QWheelEvent *>(event);
            const bool rotate=e->modifiers().testFlag(Qt::ShiftModifier);
            const double steps=e->angleDelta().y()/120.;
            emit transformRequested(0,0,rotate?1:std::pow(1.1,steps),rotate?steps*5:0);
            return true;
        }
    }
    return QWidget::eventFilter(object,event);
}
