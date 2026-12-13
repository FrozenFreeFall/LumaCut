#pragma once

#include "Types.h"
#include <QMainWindow>
#include <QThreadPool>
#include <QUndoStack>
#include <QHash>

class Preview;
class Timeline;
class Exporter;
class QPushButton;
class QLabel;
class QLineEdit;
class QComboBox;
class QDoubleSpinBox;
class QListWidget;
class QProgressDialog;
class QSlider;

class Editor final : public QMainWindow {
    Q_OBJECT
public:
    explicit Editor(QWidget *parent = nullptr);
    void openFiles(const QStringList &paths);
protected:
    void closeEvent(QCloseEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
private:
    QWidget *makeHeader();
    QWidget *makeLibrary();
    QWidget *makeMonitor();
    QWidget *makeInspector();
    QWidget *makeTimeline();
    void updateTitle();
    void updateActions();
    void refreshInspector();
    void rebuildLibrary();
    void updatePosition(qint64 ms);
    void select(int index);
    void seek(qint64 ms);
    void notice(const QString &text);
    void append(int row);
    void addFiles();
    void importFiles(QStringList paths);
    void requestPosters();
    void storePoster(const QString &path, const QImage &image);
    void change(Project next, int index, qint64 position, const QString &label);
    void apply(const Project &project, int index, qint64 position);
    void applySettings();
    void applyProperties();
    void splitAtCursor();
    void duplicate();
    void removeClip();
    void moveClip(int from, int to);
    void trimClip(int index, qint64 inMs, qint64 outMs);
    void resetProject(const Project &project, const QString &path);
    void openProject(const QString &path);
    bool save(bool saveAs = false);
    bool mayReplace();
    void startExport();

    Project project;
    QString projectPath;
    int selected = -1;
    QUndoStack history;
    QThreadPool pool;
    bool importing = false;
    int generation = 0;
    QHash<QString, QImage> posters;
    Preview *preview = nullptr;
    Timeline *timeline = nullptr;
    Exporter *exporter = nullptr;
    QProgressDialog *progress = nullptr;
    QListWidget *library = nullptr;
    QLabel *count = nullptr, *name = nullptr, *currentTime = nullptr, *totalTime = nullptr;
    QLabel *clipInfo = nullptr, *clipName = nullptr, *noSelection = nullptr, *message = nullptr;
    QWidget *properties = nullptr;
    QLineEdit *caption = nullptr;
    QComboBox *canvas = nullptr, *fps = nullptr;
    QDoubleSpinBox *start = nullptr, *end = nullptr, *speed = nullptr, *volume = nullptr;
    QPushButton *play = nullptr, *split = nullptr, *copy = nullptr, *remove = nullptr;
    QPushButton *add = nullptr, *importBtn = nullptr, *render = nullptr;
};
