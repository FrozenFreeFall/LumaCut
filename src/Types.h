#pragma once
#include <QColor>
#include <memory>
#include <QMap>
#include <QVariantMap>
#include <QUuid>
#include <QImage>
#include <QString>
#include <QVector>
#include <QtMath>

enum class MediaKind { Video, Image, Audio, Text, Gif };
struct Media {
    QString path;
    qint64 durationMs = 0;
    int width = 0, height = 0;
    bool hasAudio = false;
    MediaKind kind = MediaKind::Video;
    int audioStreams=0;
    QString folder{},tags{};
    bool favorite=false;
    QString id{}; // Optional stable media handle shared by GUI and CLI projects.
    bool estimated=false; // Imported offline media with provisional metadata.
};
struct Track {
    QString name;
    bool locked = false, hidden = false, muted = false;
    int height = 58;
    int order = 0; // larger drawn above
    int kind=0; // custom lanes only, see Project::trackKind
    bool ripple=true;
    QVariantMap fx{};
};
struct Keyframe {
    qint64 ms = 0; // relative to clip
    double x=0, y=0, scale=1, rotation=0, opacity=1, volume=1;
    QString easing{};
};
struct Clip {
    Media media;
    qint64 inMs = 0, outMs = 0;
    double speed = 1, volume = 1;
    QString caption;
    int track = 0; // 0 ripple V1, 1-2 V2/V3, 3-4 T1/T2, 5-8 A1-A4
    qint64 startMs = 0; // non-main tracks, including detached source audio
    double x=0, y=0, scale=1, rotation=0, opacity=1; // x,y fractions of canvas from center
    double cropLeft=0, cropRight=0, cropTop=0, cropBottom=0; // fractions of source
    bool flipH=false, flipV=false, reverse=false;
    double brightness=0, contrast=1, saturation=1, temperature=0, hue=0, exposure=0;
    double blur=0, sharpen=0, vignette=0;
    int mosaic=0;
    QString lut{}, mask{}; // mask: empty, circle, rect, linear
    double lutStrength=1, feather=0;
    QString chroma{}; // empty or #RRGGBB
    double similarity=0.12;
    QString transition{}; // incoming: fade, dissolve, slideleft, zoomin, fadewhite, fadeblack
    int transitionMs=500;
    int fadeInMs=0, fadeOutMs=0; // audio
    bool denoise=false, normalize=false, duck=false;
    QString font="Microsoft YaHei UI", textColor="#ffffff", outlineColor="#000000", textBackground="#9b000000";
    int fontSize=0, outline=0; // size at 1080p, 0 auto
    bool shadow=false, highlight=false;
    QString animation{}; // text: fade, slide, zoom
    QVector<Keyframe> keys{};
    bool freeze=false; // hold frame at inMs for duration()
    QString id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString groupId{},linkId{},compoundId{};
    QVariantMap fx{};
    bool audioLane=false;
    qint64 duration() const { return qMax<qint64>(1, qRound64((outMs - inMs) / speed)); }
    bool isText() const { return media.kind == MediaKind::Text; }
    bool isAudio() const { return (track>=5 && track<=8) || (track>=9 && (audioLane || media.kind==MediaKind::Audio)); }
    bool isImage() const { return media.kind == MediaKind::Image; }
    Keyframe at(qint64 localMs) const;
    void setSpeed(double value);
};

struct Project {
    // Inactive timelines are immutable, flat snapshots shared across undo entries.
    QString activeSequence="主序列";
    QMap<QString,std::shared_ptr<const Project>> sequences;
    QVector<Clip> clips;
    QVector<Media> library;
    int width = 1920, height = 1080, fps = 30;
    QVector<Track> tracks{
        {"主轨",false,false,false,78,0},{"叠加",false,false,false,56,1},{"贴图",false,false,false,56,2},
        {"字幕",false,false,false,42,3},{"标题",false,false,false,42,4},
        {"原声",false,false,false,52,5},{"配音",false,false,false,52,6},
        {"配乐",false,false,false,52,7},{"音效",false,false,false,52,8}};
    QString background="#000000";
    bool blurBackground=false;
    QVector<qint64> markers;
    qint64 rangeIn=0, rangeOut=0;
    bool loop=false, ripple=false;
    static constexpr int maxTracks=64;
    int trackKind(int i) const {
        if (i<0 || i>=tracks.size()) return -1;
        return i<3 ? 0 : i<5 ? 1 : i<9 ? 2 : tracks.at(i).kind;
    }
    int addTrack(int kind, const QString &name);
    bool removeTrack(int index);
    qint64 minimumSourceMs(const Clip &clip) const;
    QByteArray previewKey(qint64 from,qint64 until) const;
    qint64 startOf(int index) const; // index==clips.size(): mainDuration
    qint64 mainDuration() const;
    qint64 duration() const;
    int indexAt(qint64 ms) const; // main
    bool complex() const;
    int mediaIndex(const QString &path) const;
    // Sorted (start time, clip index) for a specific lane, or all visible text for -1.
    QVector<QPair<qint64,int>> subtitleRows(int track) const;
    bool split(qint64 positionMs, int index=-1);
    bool trim(int index, qint64 inMs, qint64 outMs);
    bool save(const QString &fileName, QString &error) const;
    bool load(const QString &fileName, QString &error);
    QByteArray serialize(const QString &fileName, QString &error) const;
    bool deserialize(const QString &fileName, const QByteArray &bytes, QString &error);
};

QString timeCode(qint64 ms);
QImage captionImage(const QString &caption, QSize frameSize);
QImage captionImage(const Clip &clip, QSize frameSize); // transparent canvas, text centered for T1/T2 (x,y applied by renderer), bottom for legacy captions
bool readSrt(const QString &path, QVector<Clip> &items, QString &error);
bool writeSrt(const QString &path, const Project &project, QString &error, int track=3);
