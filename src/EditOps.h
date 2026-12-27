#pragma once
#include "Types.h"
#include <QSet>

// Operations shared by timeline gestures, keyboard commands and audio tools.
// The caller publishes the resulting project as one undoable change.
namespace EditOps {
QString newId();
QSet<int> related(const Project &p, QSet<int> selection);
QSet<int> followers(const Project &p);
QVector<qint64> starts(const Project &p);
int findClip(const Project &p, const QString &id);
bool eraseRange(Project &p, qint64 begin, qint64 end, const QSet<int> &tracks = {});
void insertTime(Project &p, qint64 pos, qint64 length, const QSet<int> &tracks);
int followTrim(const Project &before, Project &after, int index, bool leadingStill=false);
void remapFollowers(const Project &before, Project &after, const QSet<int> &moved = {});
void remapSpeedCurve(const Project &before, Project &after, int index);
QVector<Clip> extract(const Project &p,const QVector<int> &ids,qint64 *end=nullptr);
int paste(Project &p, QVector<Clip> clips, qint64 base);
int place(Project &p, Clip clip, qint64 ms, bool overwrite = false);
}
