#pragma once

#include "Types.h"

#include <QTimer>
#include <QWidget>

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
    void setProject(const Project &project, qint64 positionMs);
    void seek(qint64 ms);
    void togglePlayback();
    void pause();
    bool isPlaying() const { return playing_; }
    qint64 position() const { return position_; }

signals:
    void positionChanged(qint64 ms);
    void playingChanged(bool playing);
    void errorOccurred(const QString &message);
    void importRequested();

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void fitCanvas();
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
