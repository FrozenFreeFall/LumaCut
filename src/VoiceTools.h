#pragma once
#include "Types.h"
#include <functional>

class Editor;
class QMenu;
void installVoiceTools(Editor *,QMenu *);

namespace VoiceTools {
using Progress=std::function<bool(int)>;
struct Voice {
    QString id,name,language;
};
QVector<Voice> voices(QString &error);
// A single untimed cue is narration. Timed cues start at their original
// timeline positions and are sped up only if they would overrun.
qint64 synthesize(const QVector<Clip> &cues,const QString &path,const QString &voice,int rate,
                  bool align,QString &error,const Progress &advance={},const QVector<Clip> &recordings={});
struct Processing {
    bool enhance=false,denoise=false,normalize=false;
    double lufs=-16,peak=-1.5;
    QString channel{}; // center or side (mid/side stereo matrix)
};
struct Loudness {
    double integrated=0,truePeak=0,range=0,threshold=0,offset=0;
};
// With no destination, only measure. With normalization, measure the
// processed signal first, then apply two-pass EBU R128 normalization.
bool process(const Clip &clip,const QString &dest,const Processing &options,Loudness &levels,
             QString &error,const Progress &advance={});
}
