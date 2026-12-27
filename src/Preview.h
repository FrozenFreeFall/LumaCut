#pragma once

#include "Types.h"

#include <QTimer>
#include <QWidget>

#include <QTemporaryDir>
class Exporter;
class QAudioOutput;
class QGraphicsPixmapItem;
class QGraphicsRectItem;
class QGraphicsVideoItem;
class QGraphicsView;
class QLabel;
class QMediaPlayer;

class Preview final : public QWidget {
    Q_OBJECT
public:
    explicit Preview(QWidget *parent = nullptr);
    ~Preview() override;
    void setProject(const Project &project, qint64 positionMs, int divisor=1);
    void seek(qint64 ms);
    void togglePlayback();
    void selectLayer(int index);
    bool isRendering() const;
    int cachedSegments() const {return int(segments_.size());}
    void clearSegments();
    void pause();
    bool isPlaying() const { return playing_; }
    qint64 position() const { return position_; }

signals:
    void positionChanged(qint64 ms);
    void playingChanged(bool playing);
    void errorOccurred(const QString &message);
    void importRequested();
    void cropRequested(int edge,double fraction);
    void transformRequested(double dx,double dy,double scale,double rotation);

protected:
    bool eventFilter(QObject *watched,QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void fitCanvas();
    void updateGuides();
    class LayerGuides *guides_=nullptr;
    int layer_=-1,handle_=-1;
    qint64 layerStart_=0;
    QTimer idle_;
    QHash<qint64,QByteArray> keys_;
    void requestSegment(bool ahead=false);
    void activateSegment();
    void preload(int index);
    qint64 segmentAt(qint64 position) const;
    void loopBack();
    QTemporaryDir temp_;
    Exporter *renderer_;
    QMediaPlayer *warm_=nullptr;
    QTimer renderDelay_;
    QHash<qint64,QString> segments_;
    int revision_=0, renderRevision_=0;
    qint64 rendering_=-1, activeStart_=-1, activeEnd_=0;
    Project composition_;
    QString pendingPath_;
    bool composed_=false, dragging_=false;
    QPointF origin_;
    int divisor_=1;
    void selectClip(int index);
    void setCursorTime(qint64 ms);
    void cue();
    void mediaChanged();
    void playIfReady();
    void tick();

    QMediaPlayer *player_;
    QAudioOutput *audio_;
    QGraphicsView *view_;
    QGraphicsRectItem *canvas_;
    QGraphicsVideoItem *video_;
    QGraphicsPixmapItem *caption_;
    QWidget *empty_;
    QLabel *notice_;
    QTimer clock_, scrub_, resume_;
    Project project_;
    qint64 duration_ = 0;
    qint64 position_ = 0;
    qint64 clipStart_ = 0;
    int index_ = -1;
    bool playing_ = false;
    bool loading_ = false;
    bool failed_ = false;
    QString captionText_;
};
