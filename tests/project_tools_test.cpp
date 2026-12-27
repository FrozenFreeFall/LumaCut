#include "ProjectTools.h"
#include <QApplication>
#include <QFileDialog>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QDebug>

#define CHECK(expr) do { if (!(expr)) { qCritical() << "Check failed:" << #expr << "at" << __LINE__; return 1; } } while (0)

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    app.setOrganizationName("LumaCutTests");
    app.setApplicationName(QFileInfo(temp.path()).fileName());
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    const QDir data(temp.path());
    QWidget window;
    const auto path = temp.filePath("测试.lcproj");
    Project project;
    const QString source = temp.filePath("图片.png");
    QImage image(80,64,QImage::Format_RGB32);
    image.fill(Qt::green);
    CHECK(image.save(source));
    Clip clip;
    clip.media = Media{source,5000,80,64,false,MediaKind::Image};
    clip.outMs = 3000;
    project.library = {clip.media};
    project.clips = {clip};
    QString error;
    CHECK(project.save(path,error));
    ProjectTools manager(&window);
    manager.remember(path);
    manager.remember(path);
    const auto backups = QDir(data.filePath("Backups")).entryInfoList({"*.lcproj"},QDir::Files);
    CHECK(backups.size() == 1);
    Project backup;
    CHECK(backup.load(backups.first().absoluteFilePath(),error));
    CHECK(QFileInfo(backup.clips.first().media.path) == QFileInfo(source));
    QMenu menu;
    manager.addMenu(&menu);
    QMenu *recent = menu.actions().first()->menu();
    CHECK(recent);
    recent->aboutToShow();
    QString opened;
    QObject::connect(&manager,&ProjectTools::openRequested,[&](const QString &file){ opened = file; });
    recent->actions().first()->trigger();
    CHECK(opened == path);
    QTimer dialogs;
    dialogs.setInterval(20);
    QString choose = temp.path();
    QStringList messages;
    QObject::connect(&dialogs,&QTimer::timeout,[&]{
        if (auto *file = qobject_cast<QFileDialog *>(app.activeModalWidget())) {
            file->setDirectory(choose);
            static_cast<QDialog *>(file)->accept();
        } else if (auto *box = qobject_cast<QMessageBox *>(app.activeModalWidget())) {
            messages.append(box->text());
            if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            else if (auto *btn = box->defaultButton()) btn->click();
            else box->accept();
        }
    });
    dialogs.start();
    const QDir recovery(data.filePath("Recovery"));
    auto draftCount = [&]{ return recovery.entryList({"*.lcproj"},QDir::Files).size(); };
    bool restored = false;
    QObject::connect(&manager,&ProjectTools::recovered,[&](const Project &p){ restored = p.duration() == 3000; });
    {
        ProjectTools other(&window);
        other.dirty(project);
        auto *timer = other.findChild<QTimer *>();
        CHECK(timer && timer->isActive());
        CHECK(QMetaObject::invokeMethod(timer,"timeout"));
        CHECK(draftCount() == 1);
        manager.offerRecovery();
        CHECK(!restored);
    }
    manager.offerRecovery();
    CHECK(restored && draftCount() == 1);
    manager.reset();
    CHECK(draftCount() == 0);

    const auto offline=temp.filePath("unused-offline.png");
    project.library.append({offline,5000,80,64,false,MediaKind::Image});
    manager.pack(project);
    project.library.removeLast();
    const auto packs = QDir(temp.path()).entryInfoList({"LumaCut-*"},QDir::Dirs | QDir::NoDotAndDotDot);
    CHECK(packs.size() == 1);
    Project copy;
    CHECK(copy.load(QDir(packs.first().absoluteFilePath()).filePath("LumaCut.lcproj"),error));
    CHECK(copy.library.size()==1);
    CHECK(QFileInfo(copy.library.first().path).isFile() && copy.library.first().path != source);
    CHECK(QDir(temp.path()).mkdir("new"));
    choose = temp.filePath("new");
    const QString replacement = QDir(choose).filePath("图片.png");
    CHECK(QFile::rename(source,replacement));
    Project linked;
    QObject::connect(&manager,&ProjectTools::relinked,[&](const Project &p){ linked = p; });
    manager.relink(project);
    CHECK(linked.clips.size() == 1 && linked.clips.first().media.path == replacement);
    CHECK(linked.library.first().path == replacement);
    return 0;
}
