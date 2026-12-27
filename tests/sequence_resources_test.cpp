#include "Cli.h"
#include "ProjectTools.h"
#include <QApplication>
#include <QFileDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QDebug>

#define CHECK(ok) do {if (!(ok)) {qCritical()<<"sequence resources failed at"<<__LINE__;return 1;}} while(0)

int main(int argc,char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    qputenv("LUMACUT_CLI_HOME",temp.path().toUtf8());
    app.setOrganizationName("LumaCutTests");
    app.setApplicationName(QFileInfo(temp.path()).fileName());
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    Project original;
    original.activeSequence="正片";
    const auto shared=temp.filePath("共用.png"),solo=temp.filePath("片头.png"),unused=temp.filePath("备用.png");
    QImage image(96,72,QImage::Format_RGB32);
    image.fill(Qt::darkGreen);
    CHECK(image.save(shared) && image.save(solo) && image.save(unused));
    Media common{shared,5000,96,72,false,MediaKind::Image};
    common.id="main";
    Clip first;first.media=common;first.outMs=1000;
    original.clips.append(first);original.library.append(common);
    auto extra=std::make_shared<Project>(original);
    extra->activeSequence="主序列";
    extra->library.first().id="other";extra->clips.first().media.id="other";
    Media only{solo,5000,96,72,false,MediaKind::Image};
    only.id="only";
    Clip second;second.media=only;second.outMs=1000;
    extra->library.append(only);extra->clips.append(second);
    extra->library.append({unused,5000,96,72,false,MediaKind::Image});
    original.sequences["片头"]=extra;
    QWidget window;
    ProjectTools tools(&window);
    QTimer dialogs;
    QString folder;
    QObject::connect(&dialogs,&QTimer::timeout,[&]{
        if (auto picker=qobject_cast<QFileDialog *>(app.activeModalWidget())) {
            picker->setDirectory(folder);static_cast<QDialog *>(picker)->accept();
        } else if (auto box=qobject_cast<QMessageBox *>(app.activeModalWidget())) {
            if (auto yes=box->button(QMessageBox::Yes)) yes->click();
            else if (auto btn=box->defaultButton()) btn->click();
            else box->accept();
        }
    });
    dialogs.start(20);
    QTimer::singleShot(40000,&app,[]{qFatal("Modal project tools timed out");});
    QString error;
    for (bool usedOnly:{false,true}) {
        folder=temp.filePath(usedOnly?"used":"all");
        CHECK(QDir().mkdir(folder));
        tools.pack(original,usedOnly);
        const auto packs=QDir(folder).entryInfoList({"LumaCut-*"},QDir::Dirs|QDir::NoDotAndDotDot);
        CHECK(packs.size()==1);
        const auto dir=QDir(packs.first().absoluteFilePath());
        Project copy;
        CHECK(copy.load(dir.filePath("LumaCut.lcproj"),error));
        CHECK(copy.activeSequence=="正片" && copy.sequences.contains("片头"));
        const auto sub=copy.sequences["片头"];
        CHECK(sub->library.size()==(usedOnly?2:3));
        CHECK(QDir(dir.filePath("media")).entryList(QDir::Files).size()==(usedOnly?2:3));
        CHECK(copy.library.first().path==sub->library.first().path);
        CHECK(sub->clips.last().media.path!=solo && QFileInfo(sub->clips.last().media.path).isFile());
        CHECK(extra->library.size()==3 && extra->library.first().path==shared);
    }
    folder=temp.filePath("move");
    CHECK(QDir().mkdir(folder));
    const auto newShared=QDir(folder).filePath("共用.png"),newSolo=QDir(folder).filePath("片头.png");
    CHECK(QFile::rename(solo,newSolo) && QFile::rename(shared,newShared));
    Project next;
    QObject::connect(&tools,&ProjectTools::relinked,[&](const Project &p){next=p;});
    tools.relink(original);
    CHECK(next.sequences.contains("片头") && next.clips.first().media.path==newShared);
    CHECK(next.sequences["片头"]->clips.last().media.path==newSolo);
    CHECK(next.sequences["片头"]->library.first().path==newShared);
    CHECK(extra->library.first().path==shared && extra->library.at(1).path==solo);
    dialogs.stop();
    auto estimated=std::make_shared<Project>(*extra);
    estimated->library[1].estimated=true;
    estimated->library[1].width=1280;
    estimated->library[1].tags="导入";
    estimated->clips[1].media=estimated->library.at(1);
    original.sequences["片头"]=estimated;
    const auto path=temp.filePath("offline.lcproj");
    CHECK(original.save(path,error));
    try {
        cli::Registry registry;
        auto call=[&](QJsonObject request){return cli::execute(registry,request,"multi");};
        call({{"action","project.open"},{"file",path}});
        CHECK(call({{"action","project.check"}})["issues"].toArray().size()==3);
        auto linked=call({{"action","media.relink"},{"id","main"},{"file",newShared}});
        CHECK(linked["sequences"].toArray().size()==2);
        auto result=call({{"action","media.relink"},{"sequence","片头"},{"id","only"},{"file",newSolo}});
        CHECK(result["estimated"]==false && result["width"]==96 && result["tags"]=="导入");
        CHECK(call({{"action","project.check"}})["ok"]==true);
        const auto fixed=temp.filePath("fixed.lcproj");
        call({{"action","project.saveAs"},{"file",fixed}});
        Project copy;
        CHECK(copy.load(fixed,error) && copy.sequences.contains("片头"));
        const auto sub=copy.sequences["片头"];
        CHECK(sub->library.first().id=="other" && sub->clips.first().media.path==newShared);
        CHECK(!sub->clips.last().media.estimated && sub->clips.last().media.width==96);
    } catch (const cli::Error &e) {
        qCritical()<<e.code<<e.message<<e.action;
        return 1;
    }
    return 0;
}
