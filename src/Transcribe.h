#pragma once
#include "Types.h"

class QWidget;

// Returns timed T1 cues only on success. A failed or cancelled job leaves
// the caller's existing subtitles untouched.
struct TranscribeRegion {
    qint64 start = 0, end = 0;
    bool protectManual = true;
};
bool transcribeAudio(QWidget *parent, const Project &project, QVector<Clip> &cues,
                     TranscribeRegion *region = nullptr, int selected = -1);

// Attach whisper.cpp token offsets while the cues are still source-relative.
void attachTranscriptionTimestamps(const QString &path, QVector<Clip> &cues);

// Preserve unrelated titles and subtitle fragments straddling the selected range.
int replaceTranscription(Project &project, const QVector<Clip> &cues, const TranscribeRegion &region);
