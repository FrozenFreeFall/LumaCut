#include "Timeline.h"
#include "EditOps.h"
#include <QFormLayout>
#include <QDoubleSpinBox>
#include <QDialogButtonBox>
#include <QMessageBox>

#include <QApplication>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QInputDialog>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
constexpr int gutter = 174, origin = gutter + 8, ruler = 36, bar = 12;
constexpr int minHeight = 32, maxHeight = 160;
constexpr double normalScale = 0.064; // pixels per millisecond
const QColor mint("#62ebc6"), ink("#ebedf4"), muted("#969eae"), gold("#f2c674");
const QRect loopButton(124, 5, 43, 25);

QString trackCode(const Project &p,int track)
{
    const int kind=p.trackKind(track);
    int n=1;
    for (int i=0;i<track;++i) n+=(p.trackKind(i)==kind);
    return QString(kind==2 ? "A" : kind==1 ? "T" : "V")+QString::number(n);
}

QColor accent(const Project &p,int track)
{
    if (p.trackKind(track)==2) return QColor("#9ebfff");
    if (p.trackKind(track)==1) return QColor("#d3b8ff");
    return track == 0 ? mint : QColor("#71d7ea");
}

QStringList localFiles(const QMimeData *data)
{
    QStringList result;
    for (const auto &url : data->urls())
        if (url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile()) result << url.toLocalFile();
    return result;
}

QString clipName(const Clip &c)
{
    return c.isText() ? c.caption.simplified() : QFileInfo(c.media.path).fileName();
}
}

Timeline::Timeline(QWidget *parent)
    : QWidget(parent), scroll_(new QScrollBar(Qt::Horizontal, this)),
      vertical_(new QScrollBar(Qt::Vertical, this)), autoScroll_(new QTimer(this))
{
    setAcceptDrops(true);
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(320, 163);
    connect(scroll_, &QScrollBar::valueChanged, this, [this](int step) {
        offset_ = step * pixelsPerStep_;
        update();
    });
    connect(vertical_, &QScrollBar::valueChanged, this, [this]{ update(); });
    autoScroll_->setInterval(24);
    connect(autoScroll_, &QTimer::timeout, this, [this] {
        const double old = offset_;
        const int y = vertical_->value();
        const int dx = pointer_.x() < gutter + 5 ? -12 : pointer_.x() > right() - 8 ? 12 : 0;
        if (dx) syncScroll(offset_ + dx);
        if (drag_ == Drag::Box || drag_ == Drag::Move) {
            const int dy = pointer_.y() < ruler + 4 ? -6 : pointer_.y() > bottom() - 6 ? 6 : 0;
            if (dy) vertical_->setValue(y + dy);
        }
        if (old != offset_ || y != vertical_->value()) updateDrag();
    });
    rebuildRows();
}

void Timeline::setProject(const Project &project)
{
    cancelDrag();
    project_ = project;
    duration_ = project.duration();
    position_ = qMin(position_, duration_);
    selection_.clear();
    selected_ = -1;
    QSet<QString> paths;
    for (const auto &m : project.library) paths.insert(m.path);
    for (const auto &c : project.clips) paths.insert(c.media.path);
    auto prune = [&paths](auto &map) {
        for (auto it = map.begin(); it != map.end(); )
            if (!paths.contains(it.key())) it = map.erase(it);
            else ++it;
    };
    prune(thumbnails_);
    prune(frames_);
    prune(waveform_);
    rebuildRows();
    syncScroll(offset_);
    update();
}

void Timeline::rebuildRows()
{
    rows_.clear();
    for (int i = 0; i < project_.tracks.size(); ++i) {
        Row row;
        row.track = i;
        rows_.append(row);
    }
    std::stable_sort(rows_.begin(), rows_.end(), [this](const Row &a, const Row &b) {
        if ((project_.trackKind(a.track)!=2) != (project_.trackKind(b.track)!=2)) return project_.trackKind(a.track)!=2;
        const int x = project_.tracks[a.track].order, y = project_.tracks[b.track].order;
        return project_.trackKind(a.track)!=2 ? x > y : x < y;
    });
    starts_.resize(project_.clips.size());
    qint64 mainTime = 0;
    for (int i = 0; i < project_.clips.size(); ++i) {
        const auto &c = project_.clips.at(i);
        starts_[i] = c.track ? c.startMs : mainTime;
        if (!c.track) mainTime += c.duration();
        const int r = rowFor(c.track);
        if (r >= 0) rows_[r].clips.append(i);
    }
    // Prefix high-water marks keep overlapping clips visible when scrolled.
    for (auto &row : rows_) {
        std::stable_sort(row.clips.begin(), row.clips.end(),
            [this](int a, int b){ return starts_.at(a) < starts_.at(b); });
        qint64 end = 0;
        for (int i : std::as_const(row.clips)) {
            end = qMax(end, starts_.at(i) + project_.clips.at(i).duration());
            row.maxEnds.append(end);
        }
    }
    layoutRows();
}

void Timeline::layoutRows()
{
    int y = 0;
    for (int r = 0; r < rows_.size(); ++r) {
        Row &row = rows_[r];
        row.top = y;
        row.height = drag_ == Drag::Height && r == row_ ? newHeight_ :
                     qBound(minHeight, project_.tracks.at(row.track).height, maxHeight);
        y += row.height;
    }
    vertical_->setGeometry(right(), ruler, bar, bottom() - ruler);
    vertical_->setRange(0, qMax(0, y - (bottom() - ruler)));
    vertical_->setPageStep(qMax(1, bottom() - ruler));
    vertical_->setSingleStep(22);
    if (initialLayout_ && testAttribute(Qt::WA_WState_Created) && rowFor(0) >= 0) {
        vertical_->setValue(rows_.at(rowFor(0)).top - qMax(0, (bottom() - ruler - 78) / 2));
        initialLayout_ = false;
    }
}

int Timeline::rowFor(int track) const
{
    for (int r = 0; r < rows_.size(); ++r) if (rows_[r].track == track) return r;
    return -1;
}

int Timeline::topOf(int row) const { return ruler + rows_[row].top - vertical_->value(); }
int Timeline::bottom() const { return height() - bar; }
int Timeline::right() const { return width() - bar; }

int Timeline::rowAt(double y) const
{
    if (y < ruler || y >= bottom()) return -1;
    for (int r = 0; r < rows_.size(); ++r)
        if (y >= topOf(r) && y < topOf(r) + rows_[r].height) return r;
    return -1;
}

int Timeline::clipAt(QPointF point) const
{
    const int row = rowAt(point.y());
    if (row < 0 || point.x() < qMax(double(gutter),xAt(0)) || point.x() >= right()) return -1;
    const auto &lane = rows_[row];
    const qint64 time = timeAt(point.x());
    auto it = std::upper_bound(lane.clips.cbegin(), lane.clips.cend(), time,
        [this](qint64 t, int i){ return t < starts_.at(i); });
    while (it != lane.clips.cbegin()) {
        --it;
        if (lane.maxEnds.at(it - lane.clips.cbegin()) <= time) break;
        if (starts_.at(*it) + project_.clips.at(*it).duration() > time) return *it;
    }
    return -1;
}

void Timeline::setThumbnail(const QString &path, const QImage &image)
{
    if (image.isNull()) {
        thumbnails_.remove(path);
        frames_.remove(path);
        waveform_.remove(path);
    } else {
        thumbnails_.insert(path, QPixmap::fromImage(image));
    }
    update();
}

void Timeline::setThumbnails(const QString &path, const QVector<QImage> &frames)
{
    QVector<QPixmap> tiles;
    tiles.reserve(frames.size());
    for (const auto &frame : frames) tiles.append(QPixmap::fromImage(frame));
    frames_.insert(path, tiles);
    update();
}

void Timeline::setWaveform(const QString &path, const QVector<float> &samples)
{
    waveform_.insert(path, samples);
    update();
}

QVector<int> Timeline::selectedIndices() const
{
    QVector<int> result = selection_.values();
    std::sort(result.begin(), result.end());
    return result;
}

void Timeline::setSelection(int index)
{
    if (notifyingSelection_) return;
    setSelections(index < 0 ? QVector<int>{} : QVector<int>{index});
}

void Timeline::setSelections(const QVector<int> &indices)
{
    if (notifyingSelection_) return;
    QSet<int> next;
    int primary = -1;
    for (int i : indices) {
        if (i < 0 || i >= project_.clips.size()) continue;
        next.insert(i);
        primary = i;
    }
    next=EditOps::related(project_,next);
    if (selection_ == next && selected_ == primary) return;
    selection_ = next;
    selected_ = primary;
    if (selected_ >= 0) {
        const int row = rowFor(project_.clips.at(selected_).track);
        if (row >= 0) {
            const int top = topOf(row), end = top + rows_.at(row).height;
            if (top < ruler) vertical_->setValue(rows_.at(row).top);
            else if (end > bottom()) vertical_->setValue(vertical_->value() + end - bottom());
        }
    }
    emit selectionSetChanged();
    update();
}

void Timeline::publishSelection(QSet<int> selection, int primary)
{
    selection=EditOps::related(project_,selection);
    if (selection_ == selection && selected_ == primary) return;
    selection_ = std::move(selection);
    selected_ = primary;
    notifyingSelection_ = true;
    emit selectionRequested(primary);
    notifyingSelection_ = false;
    emit selectionSetChanged();
    update();
}

void Timeline::setPosition(qint64 ms)
{
    ms = qBound<qint64>(0, ms, duration_);
    if (position_ == ms) return;
    const double old = xAt(position_);
    position_ = ms;
    const double x = xAt(ms);
    if (drag_ == Drag::None && (x < gutter || x > right() - 4))
        syncScroll(ms * scale_ - (right() - origin) * .18);
    update(0, 0, gutter, ruler);
    for (double px : {old, x})
        if (px >= gutter - 8 && px < right() + 8) update(qRound(px) - 8, 0, 17, bottom());
}

double Timeline::xAt(qint64 ms) const { return origin + ms * scale_ - offset_; }
qint64 Timeline::timeAt(double x) const
{
    return qMax<qint64>(0, qRound64((x - origin + offset_) / scale_));
}

void Timeline::resizeEvent(QResizeEvent *)
{
    scroll_->setGeometry(origin, bottom(), right() - origin, bar);
    layoutRows();
    syncScroll(offset_);
}

void Timeline::syncScroll(double offset)
{
    const int view = qMax(1, right() - origin - 8);
    const double extent = qMax(0., duration_ * scale_ - view);
    pixelsPerStep_ = qMax(1., extent / 100000000.);
    const QSignalBlocker blocker(scroll_);
    scroll_->setRange(0, qCeil(extent / pixelsPerStep_));
    scroll_->setPageStep(qMax(1, qRound(view / pixelsPerStep_)));
    scroll_->setSingleStep(qMax(1, qRound(32 / pixelsPerStep_)));
    const double next = qBound(0., offset, extent);
    scroll_->setValue(qRound(next / pixelsPerStep_));
    if (offset_ != next) {
        offset_ = next;
        update();
    }
}

void Timeline::zoomAt(double percent, double anchor)
{
    const double t = (anchor - origin + offset_) / scale_;
    const double fitScale = qMax(1, right() - origin - 8) / double(qMax<qint64>(1, duration_));
    const double scale = qBound(qMin(fitScale, normalScale / 100), normalScale * percent / 100, normalScale * 5);
    if (qFuzzyCompare(scale_, scale)) return;
    scale_ = scale;
    syncScroll(t * scale_ - anchor + origin);
    update();
    emit zoomChanged(qBound(1, qRound(scale * 100 / normalScale), 500));
}

void Timeline::setZoom(int percent)
{
    if (percent == qMax(1, qRound(scale_ * 100 / normalScale))) return;
    const double x = xAt(position_);
    zoomAt(percent, x >= gutter && x <= right() ? x : (right() + gutter) / 2.);
}

void Timeline::fit()
{
    if (duration_ > 0) zoomAt((right() - origin - 8) * 100. / (normalScale * duration_), origin);
    syncScroll(0);
}

void Timeline::paintEvent(QPaintEvent *event)
{
    QPainter p(this);
    p.fillRect(rect(), QColor("#16181e"));
    QFont font = p.font();
    font.setPixelSize(12);
    p.setFont(font);
    p.setRenderHint(QPainter::Antialiasing);
    p.save();
    p.setClipRect(QRect(0, ruler, right(), bottom() - ruler));
    for (int r = 0; r < rows_.size(); ++r) {
        const auto &row = rows_.at(r);
        const int y = topOf(r);
        if (y >= bottom() || y + row.height <= ruler) continue;
        paintHeader(p, r);
        const QRect lane(gutter, y + 1, right() - gutter, row.height - 2);
        p.fillRect(lane, project_.tracks.at(row.track).locked ? QColor("#1b1d24") : QColor("#20232b"));
        if (project_.clips.isEmpty() && row.track == 0) {
            p.setPen(muted);
            p.drawText(lane, Qt::AlignCenter, tr("拖入素材开始剪辑"));
        }
        for (const QRect &part : event->region()) {
            const QRect dirty = lane.intersected(part);
            if (dirty.isEmpty()) continue;
            p.save();
            p.setClipRect(dirty, Qt::IntersectClip);
            const auto start = timeAt(dirty.left() - 2);
            auto i = std::upper_bound(row.maxEnds.cbegin(), row.maxEnds.cend(), start) - row.maxEnds.cbegin();
            for (; i < row.clips.size() && xAt(starts_.at(row.clips.at(i))) <= dirty.right() + 2; ++i)
                paintClip(p, r, row.clips.at(i), dirty);
            p.restore();
        }
    }
    p.restore();
    paintRuler(p);
    p.setClipRect(QRect(gutter, 0, right() - gutter, bottom()));
    const double x = xAt(position_);
    if (x >= gutter - 6 && x < right() + 6) {
        p.setPen(QPen(ink, 1.5));
        p.drawLine(QPointF(x, 11), QPointF(x, bottom()));
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawPolygon(QPolygonF{{x - 6, 0}, {x + 6, 0}, {x + 6, 10}, {x, 16}, {x - 6, 10}});
    }
    paintFeedback(p);
}

void Timeline::paintRuler(QPainter &p)
{
    p.fillRect(0, 0, right(), ruler, QColor("#1c1f26"));
    p.setPen(mint);
    p.drawText(8, 0, 114, ruler, Qt::AlignVCenter, timeCode(position_));
    p.setPen(Qt::NoPen);
    p.setBrush(project_.loop ? QColor("#23534f") : QColor("#2d323d"));
    p.drawRoundedRect(loopButton, 4, 4);
    p.setPen(project_.loop ? mint : muted);
    p.drawText(loopButton, Qt::AlignCenter, tr("循环"));
    p.save();
    p.setClipRect(QRect(gutter, 0, right() - gutter, bottom()));
    qint64 major = 100000;
    for (int step : {250,500,1000,2000,5000,10000,15000,30000,60000,120000,300000,600000,1800000,3600000}) {
        major = step;
        if (step * scale_ >= 83) break;
    }
    while (major * scale_ < 83 && major < (qint64(1) << 59)) major *= 2;
    const qint64 minor = major / 5;
    const qint64 first = timeAt(gutter - 100) / minor;
    for (qint64 t = first * minor; xAt(t) <= right(); t += minor) {
        const int x = qRound(xAt(t));
        const bool full = (t % major) == 0;
        p.setPen(QColor("#515866"));
        p.drawLine(x, ruler - (full ? 11 : 5), x, ruler - 1);
        if (!full) continue;
        p.setPen(muted);
        QString label = timeCode(t);
        if (major >= 1000) label = label.section('.', 0, 0);
        else label.chop(1);
        if (t < 3600000) label.remove(0, 3);
        p.drawText(x + 3, 17, label);
    }
    qint64 start = project_.rangeIn, end = project_.rangeOut;
    if (drag_ == Drag::Range) { start = qMin(in_, out_); end = qMax(in_, out_); }
    if (end > start || start > 0) {
        const double a = xAt(start), b = xAt(end > start ? end : duration_);
        const double left = qMax(gutter * 1., a), width = qMin(b, right() * 1.) - left;
        if (width > 0) p.fillRect(QRectF(left, 21, width, 13), QColor(98,235,198,65));
        p.setPen(QPen(mint, 2));
        for (double edge : {a, b})
            if (edge >= gutter && edge < right()) p.drawLine(QPointF(edge, 21), QPointF(edge, 35));
    }
    for (qint64 m : project_.markers) {
        const double x = xAt(m);
        if (x < gutter - 5 || x > right() + 5) continue;
        p.setPen(QPen(QColor(242,198,116,110), 1, Qt::DashLine));
        p.drawLine(QPointF(x, ruler), QPointF(x, bottom()));
        p.setPen(Qt::NoPen);
        p.setBrush(gold);
        p.drawPolygon(QPolygonF{{x - 5, 23}, {x + 5, 23}, {x + 5, 30}, {x, 35}, {x - 5, 30}});
    }
    p.restore();
}

Timeline::Control Timeline::controlAt(double x) const
{
    if (x < 82 || x >= gutter) return Control::None;
    if (x < 105) return Control::Lock;
    if (x < 128) return Control::Hide;
    if (x < 151) return Control::Mute;
    return Control::More;
}

void Timeline::paintHeader(QPainter &p, int row)
{
    const auto &lane = rows_.at(row);
    const auto &track = project_.tracks.at(lane.track);
    const int y = topOf(row);
    const bool active = selected_ >= 0 && project_.clips.at(selected_).track == lane.track;
    p.fillRect(0, y + 1, gutter - 1, lane.height - 2, active ? QColor("#29333d") : QColor("#1b1e26"));
    const int center = y + lane.height / 2;
    p.setPen(accent(project_,lane.track));
    p.drawText(7, y, 24, lane.height, Qt::AlignVCenter, trackCode(project_,lane.track));
    p.setPen(ink);
    p.drawText(32, y, 49, lane.height, Qt::AlignVCenter, p.fontMetrics().elidedText(track.name, Qt::ElideRight, 48));
    p.save();
    p.translate(93, center);
    p.setPen(QPen(track.locked ? gold : muted, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(-5,-1,10,8), 1, 1);
    p.drawArc(QRectF(-3,-7,6,10), 0, 180 * 16);
    if (track.locked) p.drawLine(3, -2, 3, 0);
    p.drawLine(-3,-2,-3,0);
    p.drawLine(0,2,0,4);
    p.translate(23,0);
    if (project_.trackKind(lane.track)!=2) {
        p.setPen(QPen(track.hidden ? gold : muted, 1.5));
        p.drawEllipse(QRectF(-7,-4.5,14,9));
        p.drawEllipse(QPointF(0,0), 2., 2.);
        if (track.hidden) p.drawLine(-7,7,7,-7);
    }
    p.translate(23,0);
    if (project_.trackKind(lane.track)!=1) {
        p.setPen(QPen(track.muted ? gold : muted, 1.5));
        p.drawPolygon(QPolygonF{{-7,-2},{-4,-2},{0,-6},{0,6},{-4,2},{-7,2}});
        if (track.muted) { p.drawLine(3,-2,7,2); p.drawLine(7,-2,3,2); }
        else p.drawArc(QRectF(-6,-6,12,12), -45 * 16, 90 * 16);
    }
    p.translate(23,0);
    p.setBrush(muted);
    p.setPen(Qt::NoPen);
    for (int x : {-4,0,4}) p.drawEllipse(QPointF(x,0), 1.2, 1.2);
    p.restore();
}

void Timeline::paintClip(QPainter &p, int row, int index, const QRect &dirty)
{
    const auto &c = project_.clips.at(index);
    const auto &track = project_.tracks.at(c.track);
    const double a = xAt(starts_.at(index)), b = xAt(starts_.at(index) + c.duration());
    const double left = qMax(gutter - 10., a), w = qMax(1., qMin(right() + 10., b) - left - 2);
    const QRectF box(left, topOf(row) + 3., w, rows_.at(row).height - 6.);
    if (!box.intersects(dirty)) return;
    const QColor color = accent(project_,c.track);
    p.save();
    if (track.hidden) p.setOpacity(.45);
    else if (track.locked) p.setOpacity(.7);
    p.setPen(Qt::NoPen);
    p.setBrush(c.isAudio() ? QColor("#284269") : c.isText() ? QColor("#493c65") :
               c.track == 0 ? QColor("#21534e") : QColor("#205267"));
    p.drawRoundedRect(box, 4, 4);
    const bool hasWave = !c.isText() && c.media.hasAudio && !c.freeze && waveform_.contains(c.media.path);
    const double available = box.height() - 22;
    const double waveHeight = hasWave ? (c.isAudio() ? available : qMin(24., available * .4)) : 0.;
    if (available > 3 && !c.isText() && !c.isAudio())
        paintFrames(p, index, box.adjusted(2,20,-2,-waveHeight - 2), dirty);
    if (waveHeight > 2)
        paintWaveform(p, index, QRectF(left+2, box.bottom()-waveHeight-2, w-4, waveHeight), dirty);
    if (w > 20) {
        QString title = clipName(c);
        if (!c.compoundId.isEmpty()) title.prepend(tr("复合  "));
        if (!c.groupId.isEmpty()) title.prepend(tr("组  "));
        if (!c.linkId.isEmpty()) title.prepend(tr("联  "));
        if (c.reverse) title.prepend(tr("倒放  "));
        if (c.freeze) title.prepend(tr("定格  "));
        if (c.speed != 1.) title.prepend(QString::number(c.speed,'g',3) + "×  ");
        if (!c.transition.isEmpty()) title.prepend(tr("转场  "));
        if (c.media.hasAudio && (c.volume == 0 || track.muted)) title.prepend(tr("静音  "));
        p.setPen(ink);
        p.drawText(QRectF(left+8,box.top(),w-16,c.isText() ? box.height() : 20.),
                   Qt::AlignVCenter, p.fontMetrics().elidedText(title,Qt::ElideRight,int(w-16)));
    }
    p.setBrush(gold);
    p.setPen(Qt::NoPen);
    for (const auto &key : c.keys) {
        const double x = keyX(index,key.ms), y = box.bottom() - 6;
        if (x < left + 3 || x > left + w - 3) continue;
        p.drawPolygon(QPolygonF{{x,y-4},{x+4,y},{x,y+4},{x-4,y}});
    }
    if (selection_.contains(index)) {
        p.setOpacity(1);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(color, index == selected_ ? 2. : 1.3));
        p.drawRoundedRect(box,4,4);
        if (w > 18 && !track.locked) {
            for (double x : {a, b-8}) {
                if (x < gutter - 6 || x > right()) continue;
                p.fillRect(QRectF(x,box.top()+2,6,box.height()-4),color);
                p.fillRect(QRectF(x+2,box.center().y()-6,2,12),QColor("#20262d"));
            }
        }
    }
    p.restore();
}

void Timeline::paintFrames(QPainter &p, int index, QRectF area, const QRect &dirty)
{
    if (!area.isValid() || !area.intersects(dirty)) return;
    const auto &clip = project_.clips.at(index);
    const auto frames = frames_.constFind(clip.media.path);
    const auto poster = thumbnails_.constFind(clip.media.path);
    const bool sampled = frames != frames_.cend() && !frames->isEmpty();
    if (!sampled && poster == thumbnails_.cend()) return;
    p.save();
    p.setClipRect(area, Qt::IntersectClip);
    const double tile = qMax(18., area.height() * 16 / 9);
    const double base = xAt(starts_.at(index)) + 2;
    const double first = base + std::floor((qMax(area.left(),double(dirty.left())) - base) / tile) * tile;
    for (double x = first; x < qMin(area.right(),double(dirty.right()+1)); x += tile) {
        const QPixmap *image = nullptr;
        if (sampled) {
            const double offset = (x-base) / scale_ * clip.speed;
            const double source = clip.freeze ? clip.inMs : clip.reverse ? clip.outMs - offset : clip.inMs + offset;
            const int frame = qBound(0, int(source / qMax<qint64>(1,clip.media.durationMs) * frames->size()), int(frames->size())-1);
            image = &frames->at(frame);
        }
        if ((!image || image->isNull()) && poster != thumbnails_.cend()) image = &poster.value();
        if (image) p.drawPixmap(QRectF(x,area.top(),tile,area.height()), *image, image->rect());
    }
    p.restore();
}

void Timeline::paintWaveform(QPainter &p, int index, QRectF area, const QRect &dirty)
{
    if (!area.isValid() || !area.intersects(dirty)) return;
    const auto &clip = project_.clips.at(index);
    const auto samples = waveform_.constFind(clip.media.path);
    if (samples == waveform_.cend() || samples->isEmpty()) return;
    const double base = xAt(starts_.at(index));
    const double density = samples->size() / double(qMax<qint64>(1,clip.media.durationMs));
    auto sampleIndex = [&](double x) {
        const double elapsed = (x - base) * clip.speed / scale_;
        return qBound(0, int((clip.reverse ? clip.outMs - elapsed : clip.inMs + elapsed) * density),
                      int(samples->size())-1);
    };
    const bool silent = clip.volume == 0 || project_.tracks.at(clip.track).muted;
    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    p.fillRect(area, QColor(10,19,28,80));
    p.setPen(silent ? muted : accent(project_,clip.track));
    const double mid = area.center().y();
    for (int x = qMax(qCeil(area.left()), dirty.left()); x <= qMin(qFloor(area.right()), dirty.right()); ++x) {
        const int a = sampleIndex(x), b = sampleIndex(x+1);
        float peak = 0;
        for (int j = qMin(a,b); j <= qMax(a,b); ++j) peak = qMax(peak, samples->at(j));
        const double h = qBound(.5, peak * area.height() / 2., area.height() / 2.);
        p.drawLine(QPointF(x,mid-h),QPointF(x,mid+h));
    }
    p.restore();
}

qint64 Timeline::snapped(qint64 ms, qint64 length)
{
    guide_ = -1;
    if (!snapping_ || (QApplication::keyboardModifiers() & Qt::AltModifier)) return qMax<qint64>(0,ms);
    qint64 answer = ms;
    double closest = 8.;
    const auto consider = [&](qint64 target) {
        for (qint64 edge : {ms, ms+length}) {
            const double distance = qAbs(target - edge) * scale_;
            if (distance >= closest || ms + target - edge < 0) continue;
            closest = distance;
            guide_ = target;
            answer = ms + target - edge;
        }
    };
    consider(0);
    consider(position_);
    consider(project_.rangeIn);
    consider(project_.rangeOut);
    for (qint64 m : std::as_const(project_.markers)) consider(m);
    for (int i = 0; i < starts_.size(); ++i) {
        if (drag_ == Drag::Move && selection_.contains(i)) continue;
        if ((drag_ == Drag::In || drag_ == Drag::Out) && i == source_) continue;
        consider(starts_.at(i));
        consider(starts_.at(i) + project_.clips.at(i).duration());
    }
    return qMax<qint64>(0,answer);
}

void Timeline::command(const Project &next, const QString &label)
{
    const auto group = selection_;
    const int primary = selected_;
    emit editRequested(next, primary, position_, label);
    if (group.size() > 1) publishSelection(group, primary);
}

void Timeline::setRange(qint64 in, qint64 out)
{
    Project next = project_;
    next.rangeIn = qBound<qint64>(0,in,duration_);
    next.rangeOut = out > next.rangeIn ? qMin(out,duration_) : 0;
    if (next.rangeIn != project_.rangeIn || next.rangeOut != project_.rangeOut)
        command(next, next.rangeIn || next.rangeOut ? tr("已更新播放区间") : tr("已清除播放区间"));
}

void Timeline::toggleLoop()
{
    Project next = project_;
    next.loop = !next.loop;
    command(next, next.loop ? tr("已开启循环播放") : tr("已关闭循环播放"));
}

void Timeline::toggleMarker(qint64 ms)
{
    Project next = project_;
    if (!next.markers.removeOne(ms)) {
        next.markers.append(ms);
        std::sort(next.markers.begin(),next.markers.end());
    }
    command(next, tr("已更新标记"));
}

void Timeline::rulerMenu(qint64 time, QPoint global)
{
    for (qint64 m : std::as_const(project_.markers))
        if (qAbs(m-time)*scale_ <= 5) { time = m; break; }
    QMenu menu;
    menu.addAction(project_.markers.contains(time) ? tr("删除此标记") : tr("添加标记    M"),
                   this, [this,time]{ toggleMarker(time); });
    menu.addAction(tr("清除全部标记"), this, [this]{
        Project next = project_;
        next.markers.clear();
        command(next,tr("已清除标记"));
    })->setEnabled(!project_.markers.isEmpty());
    menu.addSeparator();
    menu.addAction(tr("设为入点    I"), this, [this,time]{ setRange(time,project_.rangeOut); });
    menu.addAction(tr("设为出点    O"), this, [this,time]{ setRange(project_.rangeIn < time ? project_.rangeIn : 0,time); });
    menu.addAction(tr("清除区间"), this, [this]{ setRange(0,0); });
    QAction *loop = menu.addAction(tr("循环播放    L"), this, &Timeline::toggleLoop);
    loop->setCheckable(true);
    loop->setChecked(project_.loop);
    menu.exec(global);
}

void Timeline::toggleControl(int row, Control button)
{
    if (row < 0 || row >= rows_.size()) return;
    Project next = project_;
    const int id = rows_.at(row).track;
    if ((project_.trackKind(id)==2 && button == Control::Hide) || (project_.trackKind(id)==1 && button == Control::Mute)) return;
    auto &track = next.tracks[id];
    switch (button) {
    case Control::Lock: track.locked = !track.locked; break;
    case Control::Hide: track.hidden = !track.hidden; break;
    case Control::Mute: track.muted = !track.muted; break;
    default: return;
    }
    command(next,tr("已更新轨道状态"));
}

int Timeline::keyAt(int index,QPointF point) const
{
    if (index<0) return -1;
    const auto &c=project_.clips.at(index);
    const int r=rowFor(c.track);
    if (r<0 || qAbs(point.y()-(topOf(r)+rows_.at(r).height-9))>6) return -1;
    double best=6.;
    int answer=-1;
    for (int k=0;k<c.keys.size();++k) {
        const double d=qAbs(point.x()-keyX(index,c.keys.at(k).ms));
        if (d<best) {best=d;answer=k;}
    }
    return answer;
}

double Timeline::keyX(int index,qint64 ms) const
{
    const auto t=starts_.at(index);
    const double left=xAt(t),right=xAt(t+project_.clips.at(index).duration());
    if (right-left<28) return xAt(t+ms);
    return qBound(left+11,xAt(t+ms),right-12);
}

void Timeline::keyMenu(QMenu &menu,int i,QPoint point)
{
    const auto &c=project_.clips.at(i);
    const int k=keyAt(i,point);
    const qint64 local=k<0 ? qBound<qint64>(0,timeAt(point.x())-starts_.at(i),c.duration()-1) : c.keys.at(k).ms;
    const bool locked=project_.tracks.at(c.track).locked;
    auto *keys=menu.addMenu(tr("关键帧   %1").arg(timeCode(local)));
    keys->addAction(tr("定位到此处"),this,[this,i,local]{
        publishSelection({i},i);
        emit cursorRequested(starts_.at(i)+local);
    });
    keys->addAction(k<0 ? tr("在此处添加关键帧…") : tr("编辑此关键帧…"),this,[this,i,local,k]{
        Project next=project_;
        auto &clip=next.clips[i];
        auto key=k<0 ? clip.at(local) : clip.keys.at(k);
        QDialog dialog(this);
        dialog.setWindowTitle(tr("时间线关键帧"));
        QFormLayout form(&dialog);
        auto number=[&](QString label,double value,double low,double high,int places=2) {
            auto *box=new QDoubleSpinBox;
            box->setDecimals(places);
            box->setRange(low,high);
            box->setValue(value);
            box->setSingleStep(places==3 ? 1./qMax(1,next.fps) : 1.);
            form.addRow(label,box);
            return box;
        };
        auto *time=number(tr("片段内时间（秒）"),local/1000.,0,clip.duration()/1000.,3);
        auto *x=number(tr("水平位置（%）"),key.x*100,-500,500);
        auto *y=number(tr("垂直位置（%）"),key.y*100,-500,500);
        auto *scale=number(tr("缩放（%）"),key.scale*100,1,1000);
        auto *angle=number(tr("旋转（°）"),key.rotation,-3600,3600);
        auto *opacity=number(tr("不透明度（%）"),key.opacity*100,0,100);
        auto *volume=number(tr("音量（%）"),key.volume*100,0,400);
        for (auto *item:{x,y,scale,angle,opacity}) item->setEnabled(!clip.isAudio());
        volume->setEnabled(clip.media.hasAudio && !clip.freeze);
        QDialogButtonBox buttons(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        form.addRow(&buttons);
        connect(&buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        connect(&buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        if (!dialog.exec()) return;
        key.ms=qRound64(time->value()*1000.);
        key.x=x->value()/100; key.y=y->value()/100;
        key.scale=scale->value()/100; key.rotation=angle->value();
        key.opacity=opacity->value()/100; key.volume=volume->value()/100;
        if (k>=0) clip.keys.removeAt(k);
        auto at=std::lower_bound(clip.keys.begin(),clip.keys.end(),key.ms,[](const Keyframe &a,qint64 t){return a.ms<t;});
        if (at!=clip.keys.end() && at->ms==key.ms) {
            if (k>=0) return void(QMessageBox::warning(this,tr("无法移动"),tr("目标时间已有关键帧。")));
            *at=key;
        } else clip.keys.insert(at,key);
        emit editRequested(next,i,next.startOf(i)+key.ms,tr("已更新关键帧"));
    })->setEnabled(!locked && (k>=0 || c.keys.size()<512));
    if (k>=0) keys->addAction(tr("删除此关键帧"),this,[this,i,k]{
        Project next=project_;
        next.clips[i].keys.removeAt(k);
        emit editRequested(next,i,position_,tr("已删除关键帧"));
    })->setEnabled(!locked);
}

void Timeline::trackMenu(int row, QPoint global)
{
    const int id = rows_.at(row).track;
    const Track track = project_.tracks.at(id);
    QMenu menu;
    menu.addAction(trackCode(project_,id) + "   " + track.name)->setEnabled(false);
    const QPoint point = mapFromGlobal(global);
    if (point.x() >= gutter) {
        const qint64 t = timeAt(point.x());
        const int hit=clipAt(point);
        if (hit>=0) keyMenu(menu,hit,point);
        QVector<int> hits;
        for (int i : std::as_const(rows_.at(row).clips)) {
            if (starts_.at(i) > t) break;
            if (starts_.at(i) + project_.clips.at(i).duration() > t) hits.append(i);
        }
        if (hits.size() > 1) {
            auto *overlaps = menu.addMenu(tr("选择重叠片段"));
            for (int i : std::as_const(hits)) {
                const QString label = timeCode(starts_.at(i)) + "  " + clipName(project_.clips.at(i)).left(55);
                overlaps->addAction(label,this,[this,i,t]{
                    publishSelection({i},i);
                    emit cursorRequested(t);
                });
            }
        }
    }
    if (id) {
        auto *follow=menu.addAction(tr("参与主轨波纹编辑"),this,[this,id]{
            Project next=project_;
            next.tracks[id].ripple=!next.tracks.at(id).ripple;
            command(next,tr("已更新轨道联动状态"));
        });
        follow->setCheckable(true);
        follow->setChecked(track.ripple);
    }
    menu.addAction(track.locked ? tr("解锁轨道") : tr("锁定轨道"), this, [this,row]{ toggleControl(row,Control::Lock); });
    if (project_.trackKind(id)!=2)
        menu.addAction(track.hidden ? tr("显示轨道") : tr("隐藏轨道"), this, [this,row]{ toggleControl(row,Control::Hide); });
    if (project_.trackKind(id)!=1)
        menu.addAction(track.muted ? tr("恢复声音") : tr("静音"), this, [this,row]{ toggleControl(row,Control::Mute); });
    menu.addSeparator();
    for (int delta : {-1, 1}) {
        const int target = row + delta;
        const bool enabled = target >= 0 && target < rows_.size() && !track.locked &&
            (project_.trackKind(id)!=2) == (project_.trackKind(rows_.at(target).track)!=2) && !project_.tracks.at(rows_.at(target).track).locked;
        menu.addAction(delta < 0 ? tr("上移一层") : tr("下移一层"), this, [this,id,target]{
            Project next = project_;
            std::swap(next.tracks[id].order, next.tracks[rows_.at(target).track].order);
            command(next,tr("已调整轨道顺序"));
        })->setEnabled(enabled);
    }
    menu.addAction(tr("设置轨道高度…"), this, [this,id,track]{
        bool ok = false;
        const int value = QInputDialog::getInt(this,tr("轨道高度"),tr("高度（像素）"),track.height,minHeight,maxHeight,1,&ok);
        if (!ok || value == track.height) return;
        Project next = project_;
        next.tracks[id].height = value;
        command(next,tr("已调整轨道高度"));
    });
    menu.exec(global);
}

void Timeline::contextMenuEvent(QContextMenuEvent *event)
{
    if (drag_ != Drag::None) cancelDrag();
    const int row = rowAt(event->pos().y());
    if (event->pos().y() < ruler) rulerMenu(qMin(duration_,timeAt(event->pos().x())),event->globalPos());
    else if (row >= 0) trackMenu(row,event->globalPos());
}

void Timeline::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) return;
    press_ = pointer_ = event->position();
    pressOffset_ = offset_;
    pressTop_ = vertical_->value();
    row_ = rowAt(press_.y());
    source_ = clipAt(press_);
    if (press_.y() < ruler) {
        if (loopButton.contains(press_.toPoint())) return toggleLoop();
        if (press_.x() < gutter) return;
        if (event->modifiers() & Qt::ShiftModifier) {
            drag_ = Drag::Range;
            in_ = out_ = qMin(duration_,timeAt(press_.x()));
        } else {
            drag_ = Drag::Seek;
        }
        autoScroll_->start();
        updateDrag();
        return;
    }
    if (row_ < 0) return;
    const auto &lane = rows_.at(row_);
    const auto &track = project_.tracks.at(lane.track);
    if (press_.x() < gutter) {
        if (press_.y() >= topOf(row_) + lane.height - 4) {
            drag_ = Drag::Height;
            newHeight_ = lane.height;
        } else {
            const auto button = controlAt(press_.x());
            if (button == Control::More || button == Control::None) trackMenu(row_, event->globalPosition().toPoint());
            else toggleControl(row_,button);
        }
        return;
    }
    const bool add = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    if (source_ < 0) {
        drag_ = Drag::Box;
        beforeBox_ = add ? selection_ : QSet<int>{};
        autoScroll_->start();
        return;
    }
    if (add && selection_.contains(source_)) {
        auto next = selection_;
        next.subtract(EditOps::related(project_,{source_}));
        publishSelection(next,next.isEmpty() ? -1 : *next.cbegin());
        return;
    }
    auto next = (add || selection_.contains(source_)) ? selection_ : QSet<int>{};
    next.insert(source_);
    const Clip clip = project_.clips.at(source_);
    const double a = xAt(starts_.at(source_)), b = a + clip.duration() * scale_;
    drag_ = Drag::Click;
    key_=keyAt(source_,press_);
    if (!track.locked && !add && key_>=0) {
        keyMs_=clip.keys.at(key_).ms;
        drag_=Drag::Key;
    } else if (!track.locked && !add && b-a > 20) {
        if (press_.x() < a+7) drag_ = Drag::In;
        else if (press_.x() > b-8) drag_ = Drag::Out;
    }
    if (drag_ == Drag::In || drag_ == Drag::Out) {
        in_ = clip.inMs;
        out_ = clip.outMs;
        next = {source_};
    }
    publishSelection(next,source_);
}

void Timeline::mouseMoveEvent(QMouseEvent *event)
{
    pointer_ = event->position();
    if (drag_ == Drag::None) {
        const int r = rowAt(pointer_.y());
        auto cursor = Qt::ArrowCursor;
        QString tip;
        if (pointer_.y() < ruler) {
            tip = loopButton.contains(pointer_.toPoint()) ? tr("循环播放 (L)") :
                tr("拖动定位，Shift 拖动选区，右键设置标记和区间");
        } else if (r >= 0) {
            const auto &lane = rows_.at(r);
            if (pointer_.x() < gutter) {
                if (pointer_.y() >= topOf(r) + lane.height - 4) {
                    cursor = Qt::SizeVerCursor;
                    tip = tr("拖动调整轨道高度");
                } else {
                    cursor = Qt::PointingHandCursor;
                    switch (controlAt(pointer_.x())) {
                    case Control::Lock: tip = tr("锁定 / 解锁轨道"); break;
                    case Control::Hide:
                        if (project_.trackKind(lane.track)!=2) tip = tr("隐藏 / 显示轨道");
                        else cursor = Qt::ArrowCursor;
                        break;
                    case Control::Mute:
                        if (project_.trackKind(lane.track)!=1) tip = tr("静音 / 恢复声音");
                        else cursor = Qt::ArrowCursor;
                        break;
                    default: tip = tr("轨道顺序和高度"); break;
                    }
                }
            } else {
                const int i = clipAt(pointer_);
                if (i >= 0) {
                    const auto &clip = project_.clips.at(i);
                    const double a = xAt(starts_.at(i)), b = a+clip.duration()*scale_;
                    const bool locked = project_.tracks.at(clip.track).locked;
                    tip = clipName(clip) + "   " + timeCode(starts_.at(i)) + " – " + timeCode(starts_.at(i)+clip.duration());
                    const int hit=keyAt(i,pointer_);
                    if (!locked && hit>=0) {
                        cursor=Qt::SizeHorCursor;
                        tip=tr("关键帧 %1 · 拖动调整时间，右键编辑或删除").arg(timeCode(clip.keys.at(hit).ms));
                    } else if (!locked) cursor = b-a>20 && (pointer_.x()<a+7 || pointer_.x()>b-8) ? Qt::SizeHorCursor : Qt::OpenHandCursor;
                }
            }
        }
        setCursor(cursor);
        if (toolTip() != tip) setToolTip(tip);
        return;
    }
    if (drag_ == Drag::Click && (pointer_-press_).manhattanLength() >= QApplication::startDragDistance()) {
        drag_ = Drag::Move;
        moving_ = selectedIndices();
        std::stable_sort(moving_.begin(),moving_.end(),[this](int a,int b){ return starts_.at(a) < starts_.at(b); });
        setCursor(Qt::ClosedHandCursor);
    }
    if (drag_ != Drag::Click && drag_ != Drag::Height && !autoScroll_->isActive()) autoScroll_->start();
    updateDrag();
}


void Timeline::planMove()
{
    rejected_.clear();
    destinations_.clear();
    proposed_.clear();
    insertBefore_ = -1;
    guide_ = -1;
    const int target = rowAt(pointer_.y());
    if (target < 0 || pointer_.x() < gutter) { rejected_ = tr("请拖到轨道内"); return; }
    const int shift = target-row_;
    // Group moves preserve row spacing. Each destination must accept its source type.
    for (int i : std::as_const(moving_)) {
        const int from = project_.clips.at(i).track;
        const int dest = rowFor(from) + shift;
        if (dest < 0 || dest >= rows_.size() || project_.trackKind(from)!=project_.trackKind(rows_.at(dest).track)) {
            rejected_ = tr("请使用同类轨道");
            return;
        }
        const int to = rows_.at(dest).track;
        if (project_.tracks.at(from).locked || project_.tracks.at(to).locked) {
            rejected_ = tr("请先解锁轨道");
            return;
        }
        destinations_.append(to);
    }
    const qint64 dx = qRound64((pointer_.x() - press_.x() + offset_ - pressOffset_) / scale_);
    const qint64 first = starts_.at(moving_.first());
    qint64 dt = snapped(starts_.at(source_)+dx,project_.clips.at(source_).duration()) - starts_.at(source_);
    dt = qMax(-first,dt);
    qint64 mainStart = 0;
    if (destinations_.contains(0)) {
        // The magnetic main track accepts insertions only at a cut.
        const qint64 t = timeAt(pointer_.x());
        for (int index : std::as_const(rows_.at(rowFor(0)).clips)) {
            if (selection_.contains(index)) continue;
            const auto &clip = project_.clips.at(index);
            if (t < starts_.at(index)+clip.duration()/2) {
                insertBefore_ = index;
                break;
            }
            mainStart += clip.duration();
        }
        dt = mainStart - starts_.at(moving_.at(destinations_.indexOf(0)));
        guide_ = mainStart;
    }
    for (int k = 0; k < moving_.size(); ++k) {
        const int i = moving_.at(k);
        const bool main = !destinations_.at(k);
        const qint64 start = main ? mainStart : starts_.at(i) + dt;
        if (start < 0) { rejected_ = tr("片段不能早于起点"); return; }
        if (!main && start > 315360000000LL) { rejected_ = tr("超出最大时间范围"); return; }
        proposed_.append(start);
        if (main) mainStart += project_.clips.at(i).duration();
    }
}

void Timeline::commitMove()
{
    if (!rejected_.isEmpty()) {
        QToolTip::showText(mapToGlobal(pointer_.toPoint()), rejected_,this);
        return;
    }
    if (moving_.isEmpty() || moving_.size() != proposed_.size()) return;
    Project next = project_;
    next.clips.clear();
    QVector<int> moved;
    int primary = -1;
    auto insert = [&]{
        for (int k = 0; k < moving_.size(); ++k) {
            Clip c = project_.clips.at(moving_.at(k));
            c.track = destinations_.at(k);
            c.startMs = c.track ? proposed_.at(k) : 0;
            c.audioLane=next.trackKind(c.track)==2;
            if (moving_.at(k) == source_) primary = int(next.clips.size());
            moved.append(int(next.clips.size()));
            next.clips.append(c);
        }
    };
    bool changed = false;
    for (int k = 0; k < moving_.size(); ++k) {
        const int i = moving_.at(k);
        if (destinations_.at(k) != project_.clips.at(i).track || starts_.at(i) != proposed_.at(k)) changed = true;
    }
    if (!changed) return;
    for (int i = 0; i < project_.clips.size(); ++i) {
        if (i == insertBefore_) insert();
        if (!selection_.contains(i)) next.clips.append(project_.clips.at(i));
    }
    if (insertBefore_ < 0) insert();
    EditOps::remapFollowers(project_,next,selection_);
    emit editRequested(next,primary,next.startOf(primary),tr("已移动 %1 个片段").arg(moved.size()));
    if (moved.size() > 1) publishSelection(QSet<int>(moved.cbegin(),moved.cend()),primary);
}

void Timeline::commitTrim()
{
    const auto &clip = project_.clips.at(source_);
    if (in_ == clip.inMs && out_ == clip.outMs) return;
    Project next = project_;
    const bool leading = drag_ == Drag::In;
    if (!next.trim(source_,in_,out_)) return;
    auto &trimmed = next.clips[source_];
    // Extending a still on its left must not move the original keyframes in the project.
    if (leading && trimmed.duration() > clip.duration() && !clip.keys.isEmpty() &&
        (clip.isText() || clip.isImage() || clip.freeze)) {
        trimmed.keys = clip.keys;
        const auto shift = trimmed.duration()-clip.duration();
        for (auto &key : trimmed.keys) key.ms += shift;
        if (trimmed.keys.size() < 512) {
            auto initial = clip.at(0);
            initial.ms = 0;
            trimmed.keys.prepend(initial);
        }
    }
    if (leading && clip.track != 0)
        trimmed.startMs = qMax<qint64>(0,clip.startMs + clip.duration() - trimmed.duration());
    const int focus=EditOps::followTrim(project_,next,source_,leading);
    const qint64 position = next.startOf(focus) + (leading ? 0 : next.clips.at(focus).duration()-1);
    emit editRequested(next,focus,position,tr("已裁剪片段"));
}

void Timeline::updateDrag()
{
    switch (drag_) {
    case Drag::None:
    case Drag::Click:
        return;
    case Drag::Key: {
        const auto &c=project_.clips.at(source_);
        const qint64 lower=key_ ? c.keys.at(key_-1).ms+1 : 0;
        const qint64 upper=key_+1<c.keys.size() ? c.keys.at(key_+1).ms-1 : c.duration();
        const qint64 dx=qRound64((pointer_.x()-press_.x()+offset_-pressOffset_)/scale_);
        keyMs_=qBound<qint64>(lower,c.keys.at(key_).ms+dx,upper);
        break;
    }
    case Drag::Seek: {
        qint64 t = qMin(duration_,timeAt(pointer_.x()));
        if (snapping_) {
            for (qint64 m : std::as_const(project_.markers))
                if (qAbs(t-m) * scale_ < 5) { t = m; break; }
        }
        emit seekRequested(t);
        return;
    }
    case Drag::Height:
        newHeight_ = qBound(minHeight,project_.tracks.at(rows_.at(row_).track).height+qRound(pointer_.y()-press_.y()),maxHeight);
        layoutRows();
        break;
    case Drag::Range:
        out_ = qMin(duration_,snapped(timeAt(pointer_.x())));
        break;
    case Drag::Move:
        planMove();
        break;
    case Drag::Box: {
        if ((pointer_-press_).manhattanLength() < QApplication::startDragDistance()) break;
        const QRectF area = QRectF(press_+QPointF(pressOffset_-offset_,pressTop_-vertical_->value()),pointer_).normalized();
        auto group = beforeBox_;
        int primary = group.isEmpty() ? -1 : *group.cbegin();
        for (int r = 0; r < rows_.size(); ++r) {
            const auto &row = rows_.at(r);
            const double y = topOf(r);
            if (y >= area.bottom() || y + row.height <= area.top()) continue;
            for (int i : row.clips) {
                if (xAt(starts_.at(i)) > area.right()) break;
                if (xAt(starts_.at(i)+project_.clips.at(i).duration()) <= area.left()) continue;
                group.insert(i);
                primary = i;
            }
        }
        publishSelection(group,primary);
        break;
    }
    case Drag::In:
    case Drag::Out: {
        const auto &c = project_.clips.at(source_);
        const bool leading = drag_ == Drag::In;
        const qint64 edge = starts_.at(source_) + (leading ? 0 : c.duration());
        const qint64 dx = qRound64((pointer_.x()-press_.x()+offset_-pressOffset_)/scale_);
        const qint64 desired = dx ? snapped(edge+dx) : edge;
        const qint64 delta = qRound64((desired-edge)*c.speed*(c.reverse ? -1 : 1));
        const qint64 minimum = qMin<qint64>(project_.minimumSourceMs(c),c.outMs-c.inMs);
        const qint64 limit = c.isText() || c.isImage() || c.freeze ? qint64(604800000) : c.media.durationMs;
        in_ = c.inMs;
        out_ = c.outMs;
        if (leading && (c.isText() || c.isImage() || c.freeze) && desired < edge)
            out_ = qMin(limit,c.outMs+qAbs(delta));
        else if (leading != c.reverse) in_ = qBound<qint64>(0,c.inMs+delta,c.outMs-minimum);
        else out_ = qBound(c.inMs+minimum,c.outMs+delta,qMax(limit,c.outMs));
        break;
    }
    }
    update();
}

void Timeline::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || drag_ == Drag::None) return;
    pointer_ = event->position();
    if (drag_ != Drag::Seek) updateDrag();
    switch (drag_) {
    case Drag::Click:
        if (event->modifiers() == Qt::NoModifier) publishSelection({source_},source_);
        emit cursorRequested(qBound(starts_.at(source_),timeAt(press_.x()),
                                    starts_.at(source_)+project_.clips.at(source_).duration()-1));
        break;
    case Drag::Key: {
        const auto t=starts_.at(source_)+keyMs_;
        if (project_.clips.at(source_).keys.at(key_).ms==keyMs_) emit cursorRequested(t);
        else {
            auto next=project_;
            next.clips[source_].keys[key_].ms=keyMs_;
            emit editRequested(next,source_,t,tr("已移动关键帧"));
        }
        break;
    }
    case Drag::Move:
        commitMove();
        break;
    case Drag::In:
    case Drag::Out:
        commitTrim();
        break;
    case Drag::Range:
        if (in_ != out_) setRange(qMin(in_,out_),qMax(in_,out_));
        break;
    case Drag::Box:
        if ((pointer_-press_).manhattanLength() < QApplication::startDragDistance()) {
            publishSelection(beforeBox_,beforeBox_.isEmpty() ? -1 : *beforeBox_.cbegin());
            emit cursorRequested(qMin(duration_,timeAt(pointer_.x())));
        }
        break;
    case Drag::Height: {
        Project next = project_;
        auto &track = next.tracks[rows_.at(row_).track];
        if (track.height != newHeight_) {
            track.height = newHeight_;
            command(next,tr("已调整轨道高度"));
        }
        break;
    }
    default: break;
    }
    cancelDrag();
}

void Timeline::cancelDrag()
{
    const bool restore = drag_ == Drag::Height;
    drag_ = Drag::None;
    if (restore) layoutRows();
    guide_ = -1;
    autoScroll_->stop();
    unsetCursor();
    update();
}

void Timeline::paintFeedback(QPainter &p)
{
    QString message;
    double x = pointer_.x();
    if (drag_ == Drag::Box) {
        p.setBrush(QColor(98,235,198,32));
        p.setPen(QPen(mint,1,Qt::DashLine));
        p.drawRect(QRectF(press_+QPointF(pressOffset_-offset_,pressTop_-vertical_->value()),pointer_).normalized());
    } else if (drag_==Drag::Key) {
        x=xAt(starts_.at(source_)+keyMs_);
        p.setPen(QPen(gold,2));
        p.drawLine(QPointF(x,ruler),QPointF(x,bottom()));
        message=tr("关键帧  %1").arg(timeCode(keyMs_));
    } else if (drag_ == Drag::Move) {
        message = rejected_;
        if (message.isEmpty() && !proposed_.isEmpty()) {
            message = tr("移动 %1 段   %2").arg(moving_.size()).arg(timeCode(proposed_.first()));
            p.save();
            p.setClipRect(QRect(gutter,ruler,right()-gutter,bottom()-ruler),Qt::IntersectClip);
            for (int k = 0; k < proposed_.size(); ++k) {
                const int r = rowFor(destinations_.at(k));
                const double a = qMax(gutter*1.,xAt(proposed_.at(k)));
                const double b = qMin(right()*1.,xAt(proposed_.at(k)+project_.clips.at(moving_.at(k)).duration()));
                if (b <= a) continue;
                p.setPen(QPen(mint,1.5));
                p.setBrush(QColor(98,235,198,90));
                p.drawRoundedRect(QRectF(a,topOf(r)+3.,b-a,rows_.at(r).height-6.),4,4);
            }
            p.restore();
        }
    } else if (drag_ == Drag::In || drag_ == Drag::Out) {
        const auto &c = project_.clips.at(source_);
        const bool leading = drag_ == Drag::In;
        const qint64 length = qRound64((out_-in_)/c.speed);
        const qint64 t = starts_.at(source_) + (leading ? c.duration()-length : length);
        x = xAt(t);
        p.setPen(QPen(mint,2));
        p.drawLine(QPointF(x,ruler),QPointF(x,bottom()));
        message = tr("时长   %1").arg(timeCode(length));
    } else if (dropping_) {
        if (dropRow_ >= 0) {
            const auto &row = rows_.at(dropRow_);
            p.fillRect(gutter,topOf(dropRow_),right()-gutter,row.height,QColor(98,235,198,30));
        }
        x = xAt(dropTime_);
        p.setPen(QPen(mint,2));
        p.drawLine(QPointF(x,ruler),QPointF(x,bottom()));
        message = timeCode(dropTime_);
    }
    if (guide_ >= 0) {
        const double px = xAt(guide_);
        p.setPen(QPen(gold,1.5,Qt::DashLine));
        p.drawLine(QPointF(px,0),QPointF(px,bottom()));
    }
    if (message.isEmpty()) return;
    const int w = p.fontMetrics().horizontalAdvance(message) + 22;
    const double left = qMax(gutter+2.,qMin(x-w*.5,right()-w-4.));
    const QRectF badge(left,ruler+3,w,26);
    p.setPen(Qt::NoPen);
    p.setBrush(drag_ == Drag::Move && !rejected_.isEmpty() ? gold : mint);
    p.drawRoundedRect(badge,5,5);
    p.setPen(QColor("#0b2621"));
    p.drawText(badge,Qt::AlignCenter,message);
}


void Timeline::keyPressEvent(QKeyEvent *event)
{
    if (drag_ != Drag::None) {
        if (event->key() == Qt::Key_Escape) cancelDrag();
        return;
    }
    if (event->matches(QKeySequence::SelectAll)) {
        QSet<int> all;
        for (int i = 0; i < project_.clips.size(); ++i) all.insert(i);
        publishSelection(all,selected_ >= 0 ? selected_ : all.isEmpty() ? -1 : 0);
        return;
    }
    if (event->modifiers() == Qt::ControlModifier &&
        (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
        const bool forward = event->key() == Qt::Key_Right;
        qint64 target = forward ? duration_ : 0;
        for (qint64 marker : std::as_const(project_.markers)) {
            if (forward && marker > position_) target = qMin(target,marker);
            if (!forward && marker < position_) target = qMax(target,marker);
        }
        emit seekRequested(target);
        return;
    }
    if (event->modifiers() == Qt::NoModifier && !event->isAutoRepeat()) {
        switch (event->key()) {
        case Qt::Key_M: return toggleMarker(position_);
        case Qt::Key_L: return toggleLoop();
        case Qt::Key_I: return setRange(position_,project_.rangeOut);
        case Qt::Key_O: return setRange(project_.rangeIn < position_ ? project_.rangeIn : 0,position_);
        case Qt::Key_Escape: return publishSelection({},-1);
        }
    }
    QWidget::keyPressEvent(event);
}

void Timeline::wheelEvent(QWheelEvent *event)
{
    if (drag_ != Drag::None) return;
    if (event->modifiers() & Qt::ControlModifier) {
        const int dy = event->angleDelta().y();
        if (dy) zoomAt(scale_*100/normalScale * std::pow(1.22,dy/120.),qMax(double(origin),event->position().x()));
    } else {
        const auto px = event->pixelDelta(), angle = event->angleDelta();
        const double dx = !px.isNull() ? px.x() + px.y() : (angle.x()+angle.y())*.5;
        if (event->modifiers() & Qt::ShiftModifier || angle.x() || !vertical_->maximum())
            syncScroll(offset_-dx);
        else
            vertical_->setValue(vertical_->value()-qRound(dx));
    }
    event->accept();
}

void Timeline::dragEnterEvent(QDragEnterEvent *event)
{
    if (localFiles(event->mimeData()).isEmpty()) return;
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void Timeline::dragMoveEvent(QDragMoveEvent *event)
{
    pointer_ = event->position();
    dropRow_ = rowAt(pointer_.y());
    dropping_ = pointer_.x() >= gutter &&
        (dropRow_ < 0 || !project_.tracks.at(rows_.at(dropRow_).track).locked);
    if (dropping_) {
        dropTime_ = snapped(timeAt(pointer_.x()));
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        guide_ = -1;
        event->ignore();
    }
    update();
}

void Timeline::dragLeaveEvent(QDragLeaveEvent *event)
{
    dropping_ = false;
    guide_ = -1;
    event->accept();
    update();
}

void Timeline::dropEvent(QDropEvent *event)
{
    const QStringList paths = localFiles(event->mimeData());
    const int row = rowAt(event->position().y());
    const int track = row < 0 ? -1 : rows_.at(row).track;
    const qint64 ms = snapped(timeAt(event->position().x()));
    dropping_ = false;
    guide_ = -1;
    update();
    if (paths.isEmpty() || event->position().x() < gutter || (track >= 0 && project_.tracks.at(track).locked)) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    emit filesDroppedAt(paths,track,ms);
}
