#pragma once

#include "Types.h"
#include <QHash>
#include <QPixmap>
#include <QSet>
#include <QWidget>

class QScrollBar;
class QTimer;
class QMenu;

class Timeline final : public QWidget {
    Q_OBJECT
public:
    explicit Timeline(QWidget *parent = nullptr);
    QSize sizeHint() const override { return {780, 250}; }
    void setProject(const Project &project);
    void setSelection(int index);
    void setSelections(const QVector<int> &indices);
    QVector<int> selectedIndices() const;
    void setPosition(qint64 ms);
    void setThumbnail(const QString &path, const QImage &image);
    void setThumbnails(const QString &path, const QVector<QImage> &frames);
    void setWaveform(const QString &path, const QVector<float> &samples);
    void setZoom(int percent);
    void setSnapping(bool enabled) { snapping_ = enabled; }
    bool snapping() const { return snapping_; }
    void fit();

signals:
    void seekRequested(qint64 ms);
    void cursorRequested(qint64 ms);
    void selectionRequested(int index);
    void selectionSetChanged();
    void moveRequested(int from, int to);
    void trimRequested(int index, qint64 inMs, qint64 outMs);
    void zoomChanged(int percent);
    void filesDropped(const QStringList &paths);
    void filesDroppedAt(const QStringList &paths, int track, qint64 ms);
    void editRequested(const Project &next, int selected, qint64 position, const QString &label);

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *) override;

private:
    enum class Drag { None, Seek, Click, Move, In, Out, Box, Range, Height, Key };
    enum class Control { None, Lock, Hide, Mute, More };
    struct Row {
        int track = 0, top = 0, height = 0;
        QVector<int> clips;
        QVector<qint64> maxEnds;
    };
    void rebuildRows();
    void layoutRows();
    int rowAt(double y) const;
    int rowFor(int track) const;
    int clipAt(QPointF point) const;
    int topOf(int row) const;
    int bottom() const;
    int right() const;
    double xAt(qint64 ms) const;
    qint64 timeAt(double x) const;
    qint64 snapped(qint64 ms, qint64 length = 0);
    void zoomAt(double percent, double anchor);
    void syncScroll(double offset);
    void updateDrag();
    void cancelDrag();
    void planMove();
    void commitMove();
    void commitTrim();
    void publishSelection(QSet<int> selection, int primary);
    void command(const Project &next, const QString &label);
    void setRange(qint64 in, qint64 out);
    void toggleMarker(qint64 ms);
    void toggleLoop();
    Control controlAt(double x) const;
    void toggleControl(int row, Control button);
    int keyAt(int index, QPointF point) const;
    double keyX(int index, qint64 ms) const;
    void keyMenu(QMenu &menu,int index,QPoint point);
    int key_ = -1;
    qint64 keyMs_ = 0;
    void trackMenu(int row, QPoint global);
    void rulerMenu(qint64 time, QPoint global);
    void paintRuler(QPainter &p);
    void paintHeader(QPainter &p, int row);
    void paintClip(QPainter &p, int row, int index, const QRect &dirty);
    void paintFrames(QPainter &p, int index, QRectF area, const QRect &dirty);
    void paintWaveform(QPainter &p, int index, QRectF area, const QRect &dirty);
    void paintFeedback(QPainter &p);

    Project project_;
    QVector<Row> rows_;
    QVector<qint64> starts_;
    QHash<QString, QPixmap> thumbnails_;
    QHash<QString, QVector<QPixmap>> frames_;
    QHash<QString, QVector<float>> waveform_;
    QScrollBar *scroll_, *vertical_;
    QTimer *autoScroll_;
    QSet<int> selection_, beforeBox_;
    int selected_ = -1;
    qint64 duration_ = 0, position_ = 0;
    double scale_ = 0.064, offset_ = 0, pixelsPerStep_ = 1;
    bool snapping_ = true, initialLayout_ = true, notifyingSelection_ = false;
    Drag drag_ = Drag::None;
    QPointF press_, pointer_;
    double pressOffset_ = 0;
    int pressTop_ = 0, source_ = -1, row_ = -1, newHeight_ = 0;
    qint64 in_ = 0, out_ = 0, guide_ = -1;
    QVector<int> moving_, destinations_;
    QVector<qint64> proposed_;
    int insertBefore_ = -1;
    QString rejected_;
    bool dropping_ = false;
    int dropRow_ = -1;
    qint64 dropTime_ = 0;
};
