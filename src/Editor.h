#pragma once

#include "Types.h"
#include <QMainWindow>
#include <QThreadPool>
#include <QUndoStack>
#include <QSet>
#include <QHash>
#include <atomic>
#include <memory>
#include <optional>
class ProjectTools;
class QMenu;

class Preview;
class Timeline;
class QPushButton;
class QLabel;
class QLineEdit;
class QComboBox;
class QDoubleSpinBox;
class QListWidget;

class Editor final : public QMainWindow {
    Q_OBJECT
public:
    explicit Editor(QWidget *parent = nullptr);
    ~Editor() override;
    void showGuide();
    void recover();
    void openFiles(const QStringList &paths);
protected:
    void closeEvent(QCloseEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
private:
    friend void installAVTools(Editor *,QMenu *);
    friend void installVoiceTools(Editor *,QMenu *);
    friend void installPaperEdit(Editor *,QMenu *);
    friend void installSeriesTools(Editor *,QMenu *);
    friend class LiveBridge;
    friend void installInsights(Editor *,QMenu *);
    friend void installGrading(Editor *,QMenu *);
    friend class ProStudio;
    quint64 liveRevision=0;
    friend void installSubtitleTools(Editor *,QMenu *);
    void installStudioMenu(QMenu *menu);
    void manageTracks();
    void manageAssets();
    void assetMenu(QMenu &menu);
    void manageCache();
    void preferences();
    void taskCenter();
    void reviewProject();
    void loadTemplate();
    void savePreset(bool applyPreset);
    void checkUpdates();
    void feedback();
    void restorePreferences();
    void updateUsage();
    void insertShape();
    void fitVideo();
    void addIntroOutro();
    void saveReport();
    void trackFile(const QString &path);
    bool writeProject(const QString &path);
    Project defaults() const;
    QByteArray fileRevision;
    std::unique_ptr<class QLockFile> writeLease;
    bool sharedProject=false;
    QSet<QString> usedPaths;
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
    void addFiles(bool appendToTimeline=false);
    void importFiles(QStringList paths, int track=-1, qint64 ms=-1);
    void insertMedia(int row, int track, qint64 at);
    void importFolder();
    void editLibrary(int action);
    void filterLibrary();
    void inspectClip(int page=0);
    void addText(int track=3, const QString &text={});
    void importSubtitles(const QString &path={});
    void exportSubtitles();
    void bilingual();
    void recognize();
    void proofread();
    void separateAudio();
    void freezeFrame();
    void speedCurve();
    void copySelection(bool cut);
    void paste();
    void installEditingMenu(QMenu *menu);
    void setBundle(int kind, bool join);
    void editCompound();
    void splitAll();
    void removeGaps();
    void batchProperties(bool paste);
    bool placeRange(const Media &source,int track,qint64 inMs,qint64 outMs,int mode);
    QVector<int> clipboardKinds;
    std::optional<Clip> copiedAttributes;
    void newProxy(int divisor);
    void requestProxy(int divisor);
    QSet<QString> proxyJobs;
    void saveCover();
    void updateClipTransform(double dx,double dy,double scale,double rotation);
    void analyze(const Media &media);
    bool editable(int i) const;
    QVector<int> selection() const;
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
    ProjectTools *tools=nullptr;
    QVector<Clip> clipboard;
    QSet<QString> analyzing;
    QThreadPool cachePool;
    std::shared_ptr<std::atomic_bool> stopped=std::make_shared<std::atomic_bool>(false);
    bool exporting=false;
    QLineEdit *filter=nullptr;
    QComboBox *category=nullptr, *sorting=nullptr, *quality=nullptr;
    QDoubleSpinBox *offsetBox=nullptr;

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
