#pragma once
#include <QString>
class QWidget;
struct Project;
struct ExportOptions;

void exportMovies(QWidget *parent, const Project &project, const QString &projectPath);
bool hasActiveExport(QWidget *parent);

// "Project settings" and an explicit output profile have different semantics
// when multiple source projects share the same queue.
ExportOptions batchOptions(const Project &project,ExportOptions options,bool inheritVideoSettings);
