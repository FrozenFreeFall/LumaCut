#pragma once
#include "Types.h"

struct MediaResult {
    Media media;
    QImage poster;
    QString error;
};

QString toolPath(const QString &name);
// Designed to run on a bounded worker pool, never on the GUI thread.
MediaResult readMedia(const QString &path);
QImage readPoster(const Media &media);
