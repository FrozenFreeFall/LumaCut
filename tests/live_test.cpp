#include "Editor.h"
#include "LiveBridge.h"
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QUndoView>
#include <QThread>

#define CHECK(x) do {if(!(x)) {qCritical()<<__LINE__<<#x;return 1;}} while(0)
using Obj=QJsonObject;

int main(int argc,char **argv) {
    qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    qputenv("LUMACUT_CLI_HOME",temp.path().toUtf8());
    Editor ed;
    ed.setAttribute(Qt::WA_DontShowOnScreen);
    ed.show();app.processEvents();
    auto toggle=ed.findChild<QAction *>("aiConnect");
    auto code=ed.findChild<QLineEdit *>("aiChannel");
    auto accept=ed.findChild<QPushButton *>("aiAccept");
    auto view=ed.findChild<QUndoView *>();
    CHECK(toggle&&code&&accept&&view&&code->text().isEmpty());
    toggle->trigger();
    app.processEvents();
    CHECK(code->text().size()==32);
    auto channel=code->text();
    auto run=[&](QString op,QStringList args=QStringList{}) {
        QProcess proc;
        proc.start(QCoreApplication::applicationDirPath()+"/LumaCut-CLI",QStringList{op,"--channel",channel}+args);
        QElapsedTimer watch;watch.start();
        while(proc.state()!=QProcess::NotRunning && watch.elapsed()<15000) {
            app.processEvents();
            proc.waitForFinished(5);
        }
        const auto data=proc.readAllStandardOutput();
        const auto reply=QJsonDocument::fromJson(data).object();
        if(reply.isEmpty() || reply.contains("error")) qInfo()<<data.left(512)<<proc.readAllStandardError().left(512);
        return reply;
    };
    auto inspect=[&]{return run("desktop.inspect")["data"].toObject();};
    const auto first=inspect();
    const auto rev=first["revision"].toString();
    CHECK(!rev.isEmpty() && first["project"].toObject()["clipCount"]==0);
    QStringList edit={"--revision",rev,"--edits",R"([{"action":"title.add","text":"标题"},{"action":"subtitle.add","text":"测试","duration":2000}])"};
    CHECK(run("desktop.apply",edit+QStringList{"--dry-run"})["data"].toObject()["changes"].toObject()["added"].toArray().size()==2);
    CHECK(!accept->isEnabled()&&view->stack()->count()==0);
    CHECK(run("desktop.apply",edit)["data"].toObject()["status"]=="pending");
    CHECK(accept->isEnabled() && view->stack()->count()==0);
    accept->click();
    CHECK(view->stack()->count()==1);
    const auto now=inspect();
    CHECK(now["project"].toObject()["clipCount"]==2);
    CHECK(run("desktop.apply",edit)["error"].toObject()["code"]=="STALE_REVISION");
    edit[1]=now["revision"].toString();
    CHECK(run("desktop.apply",edit)["data"].toObject()["status"]=="pending");
    view->stack()->undo();
    accept->click();
    CHECK(inspect()["project"].toObject()["clipCount"]==0);
    CHECK(run("desktop.status")["data"].toObject()["status"]=="stale");
    toggle->trigger();app.processEvents();
    CHECK(code->text().isEmpty());
    return 0;
}
