#pragma once
#include "Types.h"
class Editor;
class QMenu;
void installSubtitleTools(Editor *editor, QMenu *menu);
bool readSubtitles(const QString &path, QVector<Clip> &result, QString &error);
bool writeSubtitles(const QString &path, const Project &project, QString &error, int track = 3);
QVector<Clip> splitCaption(const Clip &cue, const QVector<int> &boundaries);
QVector<int> captionBreaks(const QString &text, int limit);
