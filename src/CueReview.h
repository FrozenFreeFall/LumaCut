#pragma once
#include "Types.h"
#include <functional>
#include <QJsonObject>

class QWidget;
namespace CueReview {
struct Dictionary {
    QHash<QChar,QVector<QPair<QString,QString>>> entries;
    bool load(const QMap<QString,QString> &rules,QString &error);
    bool replace(const QString &text,QString &out,QString &error) const;
};
struct Report {
    int index;
    QStringList issues;
    QString corrected;
    QVector<int> breaks;
    int glyphs;
    double cps;
};
struct Checks {
    int limit=22,minimum=500;
    double maxCps=12;
};
QVector<Report> inspect(const Project &p,int track,const Checks &checks,const Dictionary &dictionary,QString &error);
void setText(Clip &c,const QString &text);
struct Assignment {
    int index=-1,track=-1;
    QString speaker,reason;
    double db=-120,marginDb=0;
};
QVector<Assignment> assign(const Project &p,int track,const QMap<int,QString> &labels,
                           double minimumDb,double marginDb,QString &error,
                           const std::function<bool(int)> &advance={});
struct Translation {
    QString source,text,target,reason;
    bool created=false;
};
QVector<Translation> translate(Project &p,int from,int to,const QJsonObject &table,QString &error);
bool review(QWidget *parent,Project &next,QString &error);
}
