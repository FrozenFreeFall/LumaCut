#include "Timeline.h"

#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QTimer>
#include <QUrl>
#include <algorithm>

namespace {
constexpr int gutter = 96;
constexpr int origin = gutter + 12;
constexpr int ruler = 32;
constexpr int captionTop = 39;
constexpr int videoTop = 71;
constexpr int audioHeight = 32;
constexpr int scrollHeight = 12;
const QColor mint("#62ebc6");
const QColor muted("#969eae");
const QColor ink("#ebedf4");

QString tickLabel(qint64 ms, bool fractional)
{
    const auto two = [](qint64 n) { return QString::number(n).rightJustified(2, '0'); };
    const auto sec = ms / 1000;
    QString result = two(sec / 60 % 60) + ":" + two(sec % 60);
    if (sec >= 3600) result.prepend(two(sec / 3600) + ":");
    if (fractional) result += "." + two(ms % 1000 / 10);
    return result;
}

QStringList localFiles(const QMimeData *data)
{
    QStringList paths;
    for (const auto &url : data->urls()) {
        if (url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile())
            paths << url.toLocalFile();
    }
    return paths;
}
}

Timeline::Timeline(QWidget *parent)
    : QWidget(parent), scroll_(new QScrollBar(Qt::Horizontal, this)), autoScroll_(new QTimer(this))
{
    setAcceptDrops(true);
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(320, 176);
    scroll_->setStyleSheet(
        "QScrollBar:horizontal {background:#16181e; height:12px; margin:2px 0;}"
        "QScrollBar::handle:horizontal {background:#404652; min-width:32px; border-radius:4px;}"
        "QScrollBar::handle:horizontal:hover {background:#606b7a;}"
        "QScrollBar::add-line:horizontal,QScrollBar::sub-line:horizontal {width:0;}"
        "QScrollBar::add-page:horizontal,QScrollBar::sub-page:horizontal {background:transparent;}");
    connect(scroll_, &QScrollBar::valueChanged, this, [this](int step) {
        offset_ = step * pixelsPerStep_;
        update();
    });
    autoScroll_->setInterval(24);
    connect(autoScroll_, &QTimer::timeout, this, [this] {
        const int dx = pointer_.x() < gutter + 6 ? -12 : pointer_.x() > width() - 10 ? 12 : 0;
        if (!dx) return;
        const double before = offset_;
        syncScroll(offset_ + dx);
        if (offset_ != before) updateDrag();
    });
}

void Timeline::setProject(const Project &project)
{
    cancelDrag();
    clips_ = project.clips;
    starts_.clear();
    starts_.reserve(clips_.size() + 1);
    starts_.append(0);
    for (const auto &c : project.clips) starts_.append(starts_.last() + c.duration());
    if (selected_ >= clips_.size()) selected_ = -1;
    position_ = qMin(position_, starts_.last());
    if (!thumbnails_.isEmpty()) {
        QSet<QString> paths;
        for (const auto &media : project.library) paths.insert(media.path);
        for (const auto &clip : project.clips) paths.insert(clip.media.path);
        for (auto it = thumbnails_.begin(); it != thumbnails_.end(); ) {
            if (paths.contains(it.key())) ++it;
            else it = thumbnails_.erase(it);
        }
    }
    syncScroll(offset_);
    update();
}

void Timeline::setThumbnail(const QString &path, const QImage &image)
{
    if (image.isNull()) thumbnails_.remove(path);
    else thumbnails_.insert(path, QPixmap::fromImage(
        image.scaled(160, 90, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
    update();
}

void Timeline::setSelection(int index)
{
    if (selected_ == index) return;
    selected_ = index;
    update();
}

void Timeline::setPosition(qint64 ms)
{
    const qint64 next = qBound<qint64>(0, ms, starts_.last());
    if (position_ == next) return;
    const double old = xAt(position_);
    position_ = next;
    const double x = xAt(next);
    if (drag_ == Drag::None && (x < gutter + 2 || x > width() - 5))
        syncScroll(next * pixelsPerMs() - (width() - origin) * 0.18);
    // Playback only invalidates the old/new playhead strips and the time display.
    update(0, 0, gutter, ruler);
    for (double px : {old, x})
        if (px >= gutter - 8 && px < width() + 8)
            update(qRound(px) - 8, 0, 17, trackBottom() + 2);
}

double Timeline::xAt(qint64 ms) const { return origin + ms * pixelsPerMs() - offset_; }
qint64 Timeline::timeAt(double x) const
{
    return qBound<qint64>(0, qint64((x - origin + offset_) / pixelsPerMs()), starts_.last());
}

int Timeline::indexAt(double x) const
{
    if (x < xAt(0) || x >= xAt(starts_.last())) return -1;
    return int(std::upper_bound(starts_.cbegin(), starts_.cend(), timeAt(x)) - starts_.cbegin()) - 1;
}

int Timeline::trackBottom() const { return height() - scrollHeight - 8; }

void Timeline::resizeEvent(QResizeEvent *)
{
    scroll_->setGeometry(origin, height() - scrollHeight, width() - origin - 12, scrollHeight);
    syncScroll(offset_);
}

void Timeline::syncScroll(double offset)
{
    const int view = qMax(1, width() - origin - 12);
    const double extent = qMax(0.0, starts_.last() * pixelsPerMs() - view);
    // Scale long projects into QScrollBar's int range while retaining subpixel offsets.
    pixelsPerStep_ = qMax(1.0, extent / 100000000.0);
    const QSignalBlocker blocker(scroll_);
    scroll_->setRange(0, qCeil(extent / pixelsPerStep_));
    scroll_->setPageStep(qMax(1, qRound(view / pixelsPerStep_)));
    scroll_->setSingleStep(qMax(1, qRound(32 / pixelsPerStep_)));
    const double next = qBound(0.0, offset, extent);
    scroll_->setValue(qRound(next / pixelsPerStep_));
    if (offset_ != next) {
        offset_ = next;
        update();
    }
}

void Timeline::zoomAt(int percent, double anchor)
{
    const double t = (anchor - origin + offset_) / pixelsPerMs();
    const int next = qBound(10, percent, 500);
    if (next == zoom_) return;
    zoom_ = next;
    syncScroll(t * pixelsPerMs() - anchor + origin);
    update();
    emit zoomChanged(zoom_);
}

void Timeline::setZoom(int percent)
{
    const double x = xAt(position_);
    zoomAt(percent, x >= gutter && x <= width() ? x : (width() + gutter) / 2.0);
}

void Timeline::fit()
{
    if (starts_.last() > 0)
        setZoom(qFloor((width() - origin - 12) * 100.0 / (0.064 * starts_.last())));
    syncScroll(0);
}

void Timeline::paintEvent(QPaintEvent *event)
{
    QPainter p(this);
    p.fillRect(rect(), QColor("#16181e"));
    const int bottom = trackBottom();
    const int audioTop = bottom - audioHeight;
    QFont font = p.font();
    font.setPixelSize(12);
    p.setFont(font);
    p.fillRect(0, 0, width(), ruler, QColor("#1c1f26"));
    p.fillRect(0, ruler, gutter, bottom - ruler, QColor("#191c22"));
    p.fillRect(gutter, 0, 1, bottom, QColor("#2e323b"));
    const QRect caption(gutter + 1, captionTop, width() - gutter, videoTop - captionTop - 5);
    const QRect video(gutter + 1, videoTop, width() - gutter, audioTop - videoTop - 5);
    const QRect audio(gutter + 1, audioTop, width() - gutter, audioHeight);
    for (const auto &row : {caption, video, audio}) p.fillRect(row, QColor("#20232b"));
    const auto header = [&](QRect row, QString id, QString title, QColor color) {
        p.setPen(color);
        p.drawText(12, row.y(), 26, row.height(), Qt::AlignCenter, id);
        p.setPen(ink);
        p.drawText(38, row.y(), 44, row.height(), Qt::AlignCenter, title);
    };
    header(caption, "T", tr("字幕"), QColor("#c4afff"));
    header(video, "V1", tr("主轨"), mint);
    header(audio, "A1", tr("原声"), QColor("#91b8fb"));
    p.setPen(mint);
    p.drawText(0, 0, gutter, ruler, Qt::AlignCenter, timeCode(position_));

    p.setClipRect(QRect(gutter + 1, 0, width() - gutter - 1, bottom + 1));
    qint64 major = 250;
    for (int step : {250, 500, 1000, 2000, 5000, 10000, 15000, 30000, 60000}) {
        major = step;
        if (major * pixelsPerMs() >= 78) break;
    }
    const qint64 minor = major / 5;
    const qint64 first = qMax<qint64>(0, qint64((offset_ - 100) / pixelsPerMs()) / minor);
    for (qint64 tick = first; ; ++tick) {
        const double x = xAt(tick * minor);
        if (x > width()) break;
        const bool large = tick % 5 == 0;
        p.setPen(QColor("#515866"));
        p.drawLine(qRound(x), ruler - (large ? 9 : 4), qRound(x), ruler - 1);
        if (large) {
            p.setPen(muted);
            p.drawText(qRound(x) + 3, 16, tickLabel(tick * minor, major < 1000));
        }
    }
    if (clips_.isEmpty()) {
        p.setPen(muted);
        p.drawText(video, Qt::AlignCenter, tr("拖入视频开始剪辑"));
        return;
    }
    p.setRenderHint(QPainter::Antialiasing);
    const QRect tracks(gutter + 1, captionTop, width() - gutter - 1, bottom - captionTop);
    // The playhead and time display usually arrive as disjoint update regions.
    // Query just the clips that overlap each damaged strip.
    for (const QRect &part : event->region()) {
        const QRect dirty = tracks.intersected(part);
        if (dirty.isEmpty()) continue;
        p.save();
        p.setClipRect(dirty, Qt::IntersectClip);
        const qint64 t = timeAt(dirty.left() - 2);
        int i = int(std::upper_bound(starts_.cbegin(), starts_.cend(), t) - starts_.cbegin()) - 1;
        for (; i < clips_.size() && xAt(starts_[i]) <= dirty.right() + 2; ++i)
            paintClip(p, i, dirty);
        p.restore();
    }
    const double x = xAt(position_);
    if (x >= gutter - 6 && x < width() + 6) {
        p.setPen(QPen(ink, 1.5));
        p.drawLine(QPointF(x, 11), QPointF(x, bottom));
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawPolygon(QPolygonF{{x - 6, 0}, {x + 6, 0}, {x + 6, 10}, {x, 16}, {x - 6, 10}});
    }
    paintFeedback(p);
}

void Timeline::paintClip(QPainter &p, int index, const QRect &dirty)
{
    const auto &c = clips_.at(index);
    const bool selected = selected_ == index;
    const int audioTop = trackBottom() - audioHeight;
    const double start = xAt(starts_[index]), end = xAt(starts_[index + 1]);
    // Keep painter coordinates small even when a single clip spans several hours.
    const double left = qMax(gutter - 12.0, start);
    const double w = qMax(1.0, qMin(width() + 12.0, end) - left - 2);
    const QRectF video(left, videoTop, w, audioTop - videoTop - 5);
    const QRectF audio(left, audioTop, w, audioHeight);
    const QRectF caption(left, captionTop, w, videoTop - captionTop - 5);
    const auto block = [&](const QRectF &area, QColor fill) {
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawRoundedRect(area, 4, 4);
    };
    const auto label = [&](QRectF area, const QString &text, QColor color) {
        area.adjust(10, 0, -8, 0);
        if (area.width() < 14) return;
        p.setPen(color);
        p.drawText(area, Qt::AlignVCenter | Qt::AlignLeft,
                   p.fontMetrics().elidedText(text, Qt::ElideRight, int(area.width())));
    };
    if (!c.caption.isEmpty()) {
        block(caption, QColor("#473962"));
        label(caption, c.caption.simplified(), QColor("#dfd3ff"));
    }
    block(video, selected ? QColor("#246960") : QColor("#21534e"));
    const QRectF strip = video.adjusted(2, 21, -2, -2);
    const auto thumb = thumbnails_.constFind(c.media.path);
    if (thumb != thumbnails_.cend() && strip.width() > 1 && strip.intersects(dirty)) {
        p.save();
        p.setClipRect(strip, Qt::IntersectClip);
        const double tile = qMax(14.0, strip.height() * thumb->width() / thumb->height());
        const double begin = qMax(strip.left(), double(dirty.left()));
        const double first = start + 2 + qFloor((begin - start - 2) / tile) * tile;
        for (double x = first; x < qMin(strip.right(), double(dirty.right() + 1)); x += tile)
            p.drawPixmap(QRectF(x, strip.top(), tile, strip.height()), *thumb, thumb->rect());
        p.restore();
    }
    QString title = QFileInfo(c.media.path).fileName();
    if (c.speed != 1.0) title.prepend(QString::number(c.speed, 'g', 3) + "×   ");
    label(QRectF(left, videoTop, w, 21), title, ink);
    if (c.media.hasAudio) {
        const bool silent = c.volume == 0;
        block(audio, silent ? QColor("#30343e") : QColor("#263e5c"));
        label(audio, silent ? tr("已静音") : tr("原声  %1%").arg(qRound(c.volume * 100)),
              silent ? muted : QColor("#bed9ff"));
        if (w > 120 && !silent) {
            p.setPen(QPen(QColor("#47678b"), 2));
            p.drawLine(QPointF(left + 93, audio.center().y()), QPointF(left + w - 10, audio.center().y()));
            p.setPen(QPen(QColor("#91b8fb"), 2));
            p.drawLine(QPointF(left + 93, audio.center().y()),
                       QPointF(left + 93 + (w - 103) * c.volume, audio.center().y()));
        }
    }
    if (selected) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(mint, 1.6));
        p.drawRoundedRect(video, 4, 4);
        if (w > 18) {
            for (double x : {video.left(), video.right() - 6}) {
                p.fillRect(QRectF(x, video.top() + 2, 6, video.height() - 4), mint);
                p.fillRect(QRectF(x + 2, video.center().y() - 7, 2, 14), QColor("#22574f"));
            }
        }
    }
}

void Timeline::paintFeedback(QPainter &p)
{
    if (drag_ != Drag::Move && drag_ != Drag::In && drag_ != Drag::Out) return;
    QString text;
    double x;
    if (drag_ == Drag::Move) {
        const int insertion = target_ > source_ ? target_ + 1 : target_;
        x = xAt(starts_[insertion]);
        text = tr("移至第 %1 段").arg(target_ + 1);
    } else {
        const auto &c = clips_.at(source_);
        const bool leading = drag_ == Drag::In;
        const double edge = xAt(starts_[source_ + (leading ? 0 : 1)]);
        x = edge + (leading ? in_ - c.inMs : out_ - c.outMs) * pixelsPerMs() / c.speed;
        const double a = qMax(double(gutter), qMin(edge, x));
        const double b = qMin(double(width()), qMax(edge, x));
        if (b > a)
            p.fillRect(QRectF(a, videoTop, b - a, trackBottom() - videoTop),
                       QColor(98, 235, 198, 65));
        text = (leading ? tr("入点  ") : tr("出点  ")) + timeCode(leading ? in_ : out_);
    }
    if (x >= gutter && x <= width()) {
        p.setPen(QPen(mint, 2));
        p.drawLine(QPointF(x, ruler), QPointF(x, trackBottom()));
    }
    const int w = p.fontMetrics().horizontalAdvance(text) + 22;
    const double left = qBound(gutter + 3.0, pointer_.x() - w * .5, width() - w - 4.0);
    const QRectF badge(left, captionTop, w, 26);
    p.setPen(Qt::NoPen);
    p.setBrush(mint);
    p.drawRoundedRect(badge, 5, 5);
    p.setPen(QColor("#0b2621"));
    p.drawText(badge, Qt::AlignCenter, text);
}

Timeline::Drag Timeline::hitTest(QPointF point) const
{
    if (point.x() <= gutter || point.y() >= trackBottom()) return Drag::None;
    const int index = indexAt(point.x());
    if (index < 0 || point.y() < captionTop) return Drag::Seek;
    const double left = xAt(starts_[index]), right = xAt(starts_[index + 1]);
    if (point.y() < videoTop)
        return clips_[index].caption.isEmpty() ? Drag::Seek : Drag::Clip;
    if (point.y() >= trackBottom() - audioHeight)
        return clips_[index].media.hasAudio ? Drag::Clip : Drag::Seek;
    if (right - left > 20) {
        if (point.x() < left + 7) return Drag::In;
        if (point.x() >= right - 8) return Drag::Out;
    }
    return Drag::Clip;
}

void Timeline::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || clips_.isEmpty()) return;
    press_ = pointer_ = event->position();
    pressOffset_ = offset_;
    drag_ = hitTest(press_);
    if (drag_ == Drag::None) return;
    if (drag_ == Drag::Seek) {
        autoScroll_->start();
        updateDrag();
        return;
    }
    source_ = target_ = indexAt(press_.x());
    in_ = clips_.at(source_).inMs;
    out_ = clips_.at(source_).outMs;
    emit selectionRequested(source_);
}

void Timeline::mouseMoveEvent(QMouseEvent *event)
{
    pointer_ = event->position();
    if (drag_ == Drag::None) {
        switch (hitTest(pointer_)) {
        case Drag::In:
        case Drag::Out: setCursor(Qt::SizeHorCursor); break;
        case Drag::Clip: setCursor(Qt::OpenHandCursor); break;
        default: unsetCursor(); break;
        }
        return;
    }
    if (drag_ == Drag::Clip && (pointer_ - press_).manhattanLength() >= QApplication::startDragDistance()) {
        drag_ = Drag::Move;
        setCursor(Qt::ClosedHandCursor);
    }
    if (drag_ != Drag::Clip && !autoScroll_->isActive()) autoScroll_->start();
    updateDrag();
}

void Timeline::updateDrag()
{
    if (drag_ == Drag::Seek) {
        emit seekRequested(timeAt(pointer_.x()));
        return;
    }
    if (drag_ == Drag::Clip || drag_ == Drag::None) return;
    if (drag_ == Drag::Move) {
        // Snap before/after the hovered clip. Convert the insertion boundary to
        // an index in the vector after removing the source.
        const auto t = timeAt(pointer_.x());
        int boundary = int(std::upper_bound(starts_.cbegin(), starts_.cend(), t) - starts_.cbegin()) - 1;
        if (boundary < clips_.size() && t - starts_[boundary] >= starts_[boundary + 1] - t)
            ++boundary;
        target_ = boundary > source_ ? boundary - 1 : boundary;
    } else {
        const auto &c = clips_.at(source_);
        const double dx = pointer_.x() - press_.x() + offset_ - pressOffset_;
        const qint64 delta = qRound64(dx / pixelsPerMs() * c.speed);
        const qint64 minimum = qMin<qint64>(100, c.media.durationMs);
        if (drag_ == Drag::In) in_ = qBound<qint64>(0, c.inMs + delta, c.outMs - minimum);
        else out_ = qBound(c.inMs + minimum, c.outMs + delta, c.media.durationMs);
    }
    update();
}

void Timeline::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || drag_ == Drag::None) return;
    pointer_ = event->position();
    if (drag_ != Drag::Seek) updateDrag();
    const Drag action = drag_;
    cancelDrag();
    if (action == Drag::Clip) {
        emit seekRequested(qBound(starts_[source_], timeAt(press_.x()), starts_[source_ + 1] - 1));
    } else if (action == Drag::Move && source_ != target_) {
        emit moveRequested(source_, target_);
    } else if ((action == Drag::In || action == Drag::Out) &&
               (in_ != clips_.at(source_).inMs || out_ != clips_.at(source_).outMs)) {
        emit trimRequested(source_, in_, out_);
    }
}

void Timeline::cancelDrag()
{
    drag_ = Drag::None;
    autoScroll_->stop();
    unsetCursor();
    update();
}

void Timeline::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape && drag_ != Drag::None) cancelDrag();
    else QWidget::keyPressEvent(event);
}

void Timeline::wheelEvent(QWheelEvent *event)
{
    if (drag_ != Drag::None) return;
    if (event->modifiers() & Qt::ControlModifier) {
        const int delta = event->angleDelta().y();
        if (delta != 0)
            zoomAt(zoom_ + (delta > 0 ? 1 : -1) * qMax(1, qAbs(delta) / 8),
                   qMax(double(origin), event->position().x()));
    } else {
        const auto pixels = event->pixelDelta();
        const auto angle = event->angleDelta();
        const double dx = !pixels.isNull() ? pixels.x() + pixels.y() : (angle.x() + angle.y()) * .75;
        syncScroll(offset_ - dx);
    }
    event->accept();
}

void Timeline::dragEnterEvent(QDragEnterEvent *event)
{
    if (!localFiles(event->mimeData()).isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
}

void Timeline::dropEvent(QDropEvent *event)
{
    const auto paths = localFiles(event->mimeData());
    if (paths.isEmpty()) return;
    event->setDropAction(Qt::CopyAction);
    event->accept();
    emit filesDropped(paths);
}
