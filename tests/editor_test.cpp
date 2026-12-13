#include "Editor.h"
#include "MediaReader.h"
#include "Preview.h"
#include "Style.h"
#include "Timeline.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#define CHECK(expr) do { if (!(expr)) { qCritical() << "Check failed:" << #expr << "at" << __LINE__; return 1; } } while (0)

int main(int argc, char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc,argv);
    app.setStyle("Fusion");
    app.setFont(QFont("Microsoft YaHei UI", 10));
    app.setStyleSheet(styleSheet());
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto ffmpeg = toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    const QString source = dir.filePath("色彩练习 01.mp4");
    CHECK(QProcess::execute(ffmpeg, {"-nostdin", "-v", "error", "-f", "lavfi", "-i",
             "testsrc2=size=640x360:rate=25", "-t", "4", "-c:v", "mpeg4", source}) == 0);
    Editor editor;
    editor.setAttribute(Qt::WA_DontShowOnScreen);
    editor.resize(1280,800);
    editor.show();
    app.processEvents();
    if (argc > 1) editor.grab().save(QString::fromLocal8Bit(argv[1]) + "-empty.png");
    auto *list = editor.findChild<QListWidget *>();
    auto *monitor = editor.findChild<Preview *>();
    auto *timeline = editor.findChild<Timeline *>();
    CHECK(list && monitor && timeline);
    editor.openFiles({source});
    QElapsedTimer wait;
    wait.start();
    while (!list->count() && wait.elapsed() < 30000) {
        app.processEvents();
        QThread::msleep(10);
    }
    CHECK(list->count() == 1);
    CHECK(list->item(0)->icon().availableSizes().contains(QSize(240,136)));
    auto key = [&](int k, Qt::KeyboardModifiers modifiers = Qt::ControlModifier) {
        QKeyEvent e(QEvent::KeyPress, k, modifiers);
        QApplication::sendEvent(&editor, &e);
        app.processEvents();
    };
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 4000);
    timeline->seekRequested(1500);
    key(Qt::Key_B);
    CHECK(monitor->position() == 1500);
    key(Qt::Key_D);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 6500);
    key(Qt::Key_Z);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 4000);
    key(Qt::Key_Y);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 6500);
    timeline->moveRequested(2, 0);
    timeline->trimRequested(0, 1700, 3200);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 5500);
    timeline->seekRequested(3200);
    for (auto *line : editor.findChildren<QLineEdit *>()) {
        if (line->maxLength() == 100) {
            line->setText("色彩练习   /   01");
            line->editingFinished();
        }
    }
    wait.restart();
    while (wait.elapsed() < 900) {
        app.processEvents();
        QThread::msleep(15);
    }
    if (argc > 1) CHECK(editor.grab().save(QString::fromLocal8Bit(argv[1]) + "-cut.png"));
    key(Qt::Key_Delete, Qt::NoModifier);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 3000);
    return 0;
}
