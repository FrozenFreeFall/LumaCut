#pragma once

#include "Types.h"
#include <QHash>
#include <QPixmap>
#include <QWidget>

class QScrollBar;
class QTimer;

class Timeline final : public QWidget {
    Q_OBJECT
public:
    explicit Timeline(QWidget *parent = nullptr);
    QSize sizeHint() const override { return {780, 226}; }
    void setProject(const Project &project);
    void setSelection(int index);
    void setPosition(qint64 ms);
    void setThumbnail(const QString &path, const QImage &image);
    void setZoom(int percent);
    void fit();

signals:
    void seekRequested(qint64 ms);
    void selectionRequested(int index);
    void moveRequested(int from, int to);
    void trimRequested(int index, qint64 inMs, qint64 outMs);
    void zoomChanged(int percent);
    void filesDropped(const QStringList &paths);

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;

private:
    enum class Drag { None, Seek, Clip, Move, In, Out };
    double pixelsPerMs() const { return 0.064 * zoom_ / 100; }
    double xAt(qint64 ms) const;
    qint64 timeAt(double x) const;
    int indexAt(double x) const;
    int trackBottom() const;
    void zoomAt(int percent, double anchor);
    void syncScroll(double offset);
    void updateDrag();
    void cancelDrag();
    Drag hitTest(QPointF point) const;
    void paintClip(QPainter &p, int index, const QRect &dirty);
    void paintFeedback(QPainter &p);

    QVector<Clip> clips_;
    QVector<qint64> starts_{0};  // Includes the exclusive end of the last clip.
    QHash<QString, QPixmap> thumbnails_;
    QScrollBar *scroll_;
    QTimer *autoScroll_;
    int selected_ = -1;
    qint64 position_ = 0;
    int zoom_ = 100;
    double offset_ = 0;
    double pixelsPerStep_ = 1;
    Drag drag_ = Drag::None;
    QPointF press_, pointer_;
    double pressOffset_ = 0;
    int source_ = -1, target_ = -1;
    qint64 in_ = 0, out_ = 0;
};
