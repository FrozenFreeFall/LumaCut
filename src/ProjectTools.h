#pragma once

#include "Types.h"
#include <QObject>
#include <memory>

class QWidget;
class QMenu;
class QTimer;
class QLockFile;

void installLogHandler();

class ProjectTools final : public QObject {
    Q_OBJECT
public:
    explicit ProjectTools(QWidget *parent);
    ~ProjectTools() override;
    void addMenu(QMenu *menu);
    void remember(QString path);
    void reset();
    void dirty(const Project &p);
    void offerRecovery();
    void relink(const Project &p);
    void pack(const Project &p,bool usedOnly=false);
signals:
    void recovered(const Project &p);
    void relinked(const Project &p);
    void openRequested(const QString &path);
private:
    bool flushDraft();
    QWidget *window_;
    QTimer *timer_;
    Project pending_;
    QString draft_;
    std::unique_ptr<QLockFile> lock_;
    bool reported_ = false;
};
