#include "Editor.h"
#include "Preview.h"
#include "Timeline.h"
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

class GuideReceiver : public QObject {
    Q_OBJECT
public:
    QUrl url;
public slots:
    void open(const QUrl &requested) { url=requested; }
};

#define CHECK(expr) do { if (!(expr)) { qCritical() << __LINE__ << #expr; return 1; } } while(0)

int main(int argc,char **argv) {
    qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    app.setApplicationName(QFileInfo(temp.path()).fileName());
    app.setOrganizationName("LumaCutTests");
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    Project p;
    CHECK(p.addTrack(0,"额外视频")==9 && p.addTrack(1,"译文")==10 && p.addTrack(2,"伴奏")==11);
    p.ripple=true;
    p.tracks[10].ripple=false;
    p.tracks[11].fx["pan"]=.5;
    Clip caption;caption.media={"",604800000,0,0,false,MediaKind::Text};caption.track=10;caption.caption="字幕";
    caption.groupId="g1";caption.linkId="l1";caption.compoundId="parent/child";
    caption.startMs=5312;caption.outMs=3000;caption.fx["shape"]=1;
    caption.keys={{1000,1.,0,1.,0,1.,1.,"in"}};
    CHECK(caption.at(500).x==.25);
    CHECK(captionImage(caption,{500,350}).pixelColor(250,175).alpha()>100);
    p.clips={caption};
    CHECK(!p.removeTrack(10) && !p.removeTrack(0));
    CHECK(p.removeTrack(9) && p.clips.first().track==9 && p.trackKind(9)==1 && p.trackKind(10)==2);
    const auto first=p.previewKey(0,5000),second=p.previewKey(5000,8312);
    p.clips[0].caption="改过的字幕";
    CHECK(first==p.previewKey(0,5000) && second!=p.previewKey(5000,8312));
    p.tracks.last().fx["solo"]=true;
    CHECK(first!=p.previewKey(0,5000));
    p.tracks.last().fx.clear();
    auto file=temp.filePath("project.lcproj");
    QString error;
    Project saved;
    CHECK(p.save(file,error) && saved.load(file,error));
    CHECK(saved.ripple && saved.tracks.size()==11 && !saved.tracks[9].ripple);
    CHECK(saved.clips.first().id==caption.id && saved.clips.first().linkId=="l1");
    CHECK(saved.clips.first().at(500).x==.25 && saved.clips.first().fx.value("shape").toInt()==1);
    Editor editor;
    editor.setAttribute(Qt::WA_DontShowOnScreen);
    editor.show();editor.openFiles({file});
    CHECK(!editor.windowTitle().contains("只读"));
    {
        Editor other;other.openFiles({file});
        CHECK(other.windowTitle().contains("只读"));
    }
    auto find=[&](QString text)->QAction* {
        for (auto *action:editor.findChildren<QAction*>()) if (action->text()==text) return action;
        return nullptr;
    };
    const auto guidePath=app.applicationDirPath()+"/docs/guide.html";
    CHECK(QFileInfo(guidePath).isFile());
    auto *help=find("快速入门与使用帮助…");CHECK(help);
    GuideReceiver receiver;
    QDesktopServices::setUrlHandler("file",&receiver,"open");
    help->trigger();
    QDesktopServices::unsetUrlHandler("file");
    CHECK(receiver.url==QUrl::fromLocalFile(guidePath));
    for (QString command:{"管理轨道…","偏好设置与快捷键…","素材与公共库…","图形与指示箭头…","工程完整性检查…","缓存与代理…"}) {
        auto *a=find(command);CHECK(a);
        bool acted=false;
        QTimer::singleShot(0,&editor,[&]{
            auto *dialog=qobject_cast<QDialog*>(app.activeModalWidget());
            if (!dialog) return;
            acted=true;
            if (command=="管理轨道…") {
                for (auto *btn:dialog->findChildren<QPushButton*>()) if (btn->text()=="＋ 视频") {btn->click();break;}
                auto *grid=dialog->findChild<QTableWidget*>();
                acted=grid && grid->rowCount()==12;
                dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            } else dialog->reject();
        });
        a->trigger();
        CHECK(acted);
    }
    auto *save=find("保存工程");CHECK(save);
    save->trigger();
    CHECK(saved.load(file,error) && saved.tracks.size()==12);
    saved.width=720;
    CHECK(saved.save(file,error));
    bool warned=false;
    QTimer::singleShot(0,&editor,[&]{
        auto *box=qobject_cast<QMessageBox*>(app.activeModalWidget());
        if (box) {warned=box->windowTitle().contains("变化");box->accept();}
    });
    save->trigger();
    CHECK(warned && saved.load(file,error) && saved.width==720);
    return 0;
}

#include "studio_test.moc"
