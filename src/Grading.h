#pragma once
#include "Types.h"
#include <QJsonObject>
#include <functional>

class Editor;
class QMenu;
void installGrading(Editor *editor, QMenu *menu);

namespace grading {
QImage frame(const Project &p, qint64 time, QString &error, std::function<bool()> cancelled={});
struct Scope {
    QImage chart;
    QJsonObject stats;
};
Scope scope(const QImage &input,const QString &kind);
}
