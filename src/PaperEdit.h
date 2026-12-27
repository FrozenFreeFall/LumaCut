#pragma once
#include "Types.h"
#include <functional>

class Editor;
class QMenu;
void installPaperEdit(Editor *,QMenu *);

namespace PaperEdit {
struct Glyph {
    int from=0,to=0; // UTF-16 offsets, never split grapheme clusters
    qint64 ms=0; // relative to cue
};
struct Cut {
    qint64 start=0,end=0; // original timeline, [start, end)
    QString id{},text{},reason{};
    int from=-1,to=-1;
    bool estimated=false;
};
using Cuts=QVector<Cut>;
struct Transcript {
    QVector<Glyph> glyphs;
    bool timed=false;
    explicit Transcript(const Clip &cue);
    bool select(const Clip &cue,int from,int to,Cut &result,QString reason="text") const;
    bool edits(const Clip &cue,const QString &keep,Cuts &out) const;
};
bool isCue(const Clip &clip);
QStringList defaultFillers();
Cuts fillers(const Clip &cue,const QStringList &words);
Cuts merge(Cuts cuts);
qint64 total(const Cuts &ranges);
bool apply(Project &p,const Cuts &cuts,QString &error,const std::function<bool()> &cancelled={});
}
