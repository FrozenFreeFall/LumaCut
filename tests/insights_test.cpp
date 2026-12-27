#include "Editor.h"
#include "MediaReader.h"
#include "Timeline.h"
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QListWidget>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#define VERIFY(expr) do { if (!(expr)) { qCritical()<<"Failed"<<#expr<<"at"<<__LINE__;return 1;} } while(false)

namespace {
QAction *action(Editor &editor,const QString &title) {
    for (auto *a:editor.findChildren<QAction *>()) if (a->text()==title) return a;
    return nullptr;
}
QPushButton *button(QWidget *parent,const QString &name) {
    for (auto *b:parent->findChildren<QPushButton *>()) if (b->text()==name) return b;
    return nullptr;
}
}

int main(int argc,char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    QTemporaryDir tmp;
    VERIFY(tmp.isValid());
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,tmp.path());
    qputenv("LUMACUT_CACHE_DIR",tmp.filePath("cache").toLocal8Bit());
    const auto ffmpeg=toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    auto source=tmp.filePath("cuts.mp4");
    VERIFY(QProcess::execute(ffmpeg,{"-v","error","-nostdin","-f","lavfi","-i",
        "color=c=red:s=320x180:r=25:d=1[a];color=c=blue:s=320x180:r=25:d=1[b];[a][b]concat=n=2:v=1:a=0",
        "-c:v","mpeg4",source})==0);
    Editor editor;
    editor.setAttribute(Qt::WA_DontShowOnScreen);
    editor.show();
    app.processEvents();
    const auto list=editor.findChild<QListWidget *>();
    const auto timeline=editor.findChild<Timeline *>();
    const auto analyze=action(editor,"智能素材分析…");
    const auto grade=action(editor,"高级调色…");
    const auto scopes=action(editor,"示波器…");
    VERIFY(list && timeline && analyze && grade && scopes);
    editor.openFiles({source});
    QElapsedTimer timeout;
    timeout.start();
    while (!list->count() && timeout.elapsed()<15000) {app.processEvents();QThread::msleep(10);}
    VERIFY(list->count()==1);
    timeline->selectionRequested(0);timeline->seekRequested(500);
    int state=0;
    QTimer timer;
    timer.setInterval(50);
    QObject::connect(&timer,&QTimer::timeout,&editor,[&] {
        auto dlg=qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dlg) return;
        if (timeout.elapsed()>30000) {dlg->reject();return;}
        if (dlg->windowTitle()=="智能素材分析") {
            auto table=dlg->findChild<QTableWidget *>();
            auto run=button(dlg,"开始分析");
            auto split=button(dlg,"在选中位置分割");
            if (!table || !run || !split) {dlg->reject();return;}
            if (!state) {state=1;run->click();}
            else if (state==1 && run->isEnabled()) {
                if (table->rowCount()!=1 || !table->item(0,0) || table->item(0,0)->data(Qt::UserRole).toLongLong()!=1000)
                    dlg->reject();
                else {state=2;split->click();}
            } else if (state==2 && run->isEnabled()) dlg->reject();
        } else if (dlg->windowTitle()=="高级调色") {
            auto add=button(dlg,"添加色域");
            if (!add) {dlg->reject();return;}
            add->click();state=3;
            dlg->accept();
        } else if (dlg->windowTitle().startsWith("时间线示波器")) {
            if (auto combo=dlg->findChild<QComboBox *>()) {
                combo->setCurrentIndex(1);combo->setCurrentIndex(2);
                auto viewer=dlg->findChild<QLabel *>();
                if (viewer && !viewer->pixmap().isNull()) state=4;
            }
            dlg->accept();
        }
    });
    timer.start();analyze->trigger();
    VERIFY(state==2);
    timeline->selectionRequested(1);
    VERIFY(timeline->selectedIndices().contains(1));
    grade->trigger();VERIFY(state==3);
    scopes->trigger();VERIFY(state==4);
    timer.stop();
    return 0;
}
