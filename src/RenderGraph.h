#pragma once

#include "Exporter.h"

// Bound the number of simultaneous decoders. All windows share the same
// output frame grid, so rounding never accumulates at cuts.
QVector<qint64> renderCuts(const Project &project, const ExportOptions &settings);
bool buildRenderGraph(const Project &project, const ExportOptions &settings,
                      qint64 firstFrame, qint64 nextFrame, const QString &folder,
                      bool video, bool audio, bool staging, QStringList &args, QString &error);
