#pragma once
#include "Types.h"
#include <functional>

class Editor;
class QMenu;
class QWidget;

void installAVTools(Editor *editor, QMenu *menu);
bool editRegion(QWidget *parent, Clip &clip, qint64 cursor,bool trackOnly=false);

namespace AVAnalysis {
bool applyTrack(Project &project,int source,int follower,const QVariantList &points);
struct Envelope {
    QVector<double> rms; // 10 ms bins of normalized mono audio
    QVector<QPair<qint64,qint64>> pauses(double thresholdDb, qint64 minimum, qint64 padding) const;
    QVector<qint64> onsets() const;
    int offset(const Envelope &other, double &confidence) const;
};
bool readEnvelope(const Clip &clip,Envelope &result,QString &error,bool shortSample,
                  const std::function<bool(int)> &advance={});
}
