#include "Editor.h"
#include "Preview.h"
#include "MediaReader.h"
#include "Style.h"
#include "EditOps.h"
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTextBrowser>
#include <QVersionNumber>
#include <QVBoxLayout>
#include <cmath>

namespace {
const auto home=QStringLiteral("https://github.com/FrozenFreeFall/LumaCut");
// Score candidate crops on the unpadded thumbnail. A soft centre prior
// keeps flat scenes stable and the edge map favours regions with detail.
QPointF framingOffset(const Clip &clip,const QImage &thumbnail,double canvasRatio) {
    if (thumbnail.isNull() || clip.media.width<1 || clip.media.height<1) return {};
    const auto unit=qMin(double(thumbnail.width())/clip.media.width,double(thumbnail.height())/clip.media.height);
    const double width=clip.media.width*unit,height=clip.media.height*unit;
    auto bounds=QRectF((thumbnail.width()-width)*.5+width*clip.cropLeft,
                       (thumbnail.height()-height)*.5+height*clip.cropTop,
                       width*(1-clip.cropLeft-clip.cropRight),height*(1-clip.cropTop-clip.cropBottom));
    auto image=thumbnail.copy(bounds.toRect().intersected(thumbnail.rect())).convertToFormat(QImage::Format_Grayscale8);
    if (image.width()<6 || image.height()<6) return {};
    const bool wide=image.width()>image.height()*canvasRatio;
    const int length=wide?image.width():image.height();
    const int kept=qBound(2,qRound(wide?image.height()*canvasRatio:image.width()/canvasRatio),length);
    QVector<double> energy(length);
    for (int y=1;y<image.height()-1;++y) {
        auto *here=image.constScanLine(y);
        for (int x=1;x<image.width()-1;++x) {
            const int dx=here[x+1]-here[x-1],dy=image.constScanLine(y+1)[x]-image.constScanLine(y-1)[x];
            energy[wide?x:y]+=qMin(160,qAbs(dx)+qAbs(dy));
        }
    }
    int best=(length-kept)/2;
    double score=0;
    for (int i=0;i<=length-kept;++i) {
        double sum=0;
        for (int x=0;x<kept;++x) sum+=energy[i+x]*(1.-.6*std::pow(2.*x/kept-1,2));
        sum*=1.-.3*std::pow((2.*i+kept-length)/length,2);
        if (sum>score) {score=sum;best=i;}
    }
    const auto delta=qBound(-5.,((length-kept)*.5-best)/kept,5.);
    return wide?QPointF(clip.flipH?-delta:delta,0):QPointF(0,clip.flipV?-delta:delta);
}
QDialogButtonBox *buttons(QDialog &d) {
    auto *b=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    QObject::connect(b,&QDialogButtonBox::accepted,&d,&QDialog::accept);
    QObject::connect(b,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    return b;
}
QString saveAs(QWidget *parent,QString title,QString ext) {
    auto file=QFileDialog::getSaveFileName(parent,title,{},QString("LumaCut (*.%1)").arg(ext));
    if (!file.isEmpty() && !file.endsWith("."+ext,Qt::CaseInsensitive)) {
        file+="."+ext;
        if (QFileInfo::exists(file) && QMessageBox::question(parent,"覆盖已有文件？",file)!=QMessageBox::Yes) return {};
    }
    return file;
}
}
void Editor::installStudioMenu(QMenu *menu) {
    menu->addAction("素材与公共库…",this,&Editor::manageAssets);
    auto *templates=menu->addMenu("模板与预设");
    templates->addAction("保存工程模板…",this,[this]{
        const auto path=saveAs(this,"保存模板 · 素材仍引用本地文件","lctpl");
        if (path.isEmpty()) return;
        QString error;
        if (!project.save(path,error)) QMessageBox::warning(this,"保存模板失败",error);
        else notice("模板已保存。跨设备使用请同时打包素材。");
    });
    templates->addAction("从模板新建…",this,&Editor::loadTemplate);
    templates->addAction("插入片头或片尾…",this,&Editor::addIntroOutro);
    templates->addSeparator();
    templates->addAction("导出当前效果预设…",this,[this]{savePreset(false);});
    templates->addAction("导入并应用预设…",this,[this]{savePreset(true);});
    menu->addAction("后台任务…",this,&Editor::taskCenter);
    menu->addAction("缓存与代理…",this,&Editor::manageCache);
    menu->addAction("偏好设置与快捷键…",this,&Editor::preferences);
    menu->addSeparator();
    menu->addAction("快速入门与使用帮助…",this,&Editor::showGuide);
    menu->addAction("检查更新…",this,&Editor::checkUpdates);
    menu->addAction("导出诊断报告…",this,&Editor::saveReport);
    menu->addAction("反馈问题…",this,&Editor::feedback);
    menu->addAction("关于 LumaCut…",this,[this]{
        QMessageBox about(this);
        about.setIconPixmap(glyph(Symbol::Logo).pixmap(60));
        about.setWindowTitle("关于 LumaCut 轻剪");
        about.setTextFormat(Qt::RichText);
        about.setTextInteractionFlags(Qt::TextBrowserInteraction);
        about.setText("<h2>LumaCut 轻剪 "+QCoreApplication::applicationVersion()+"</h2>"
            "八位一组软件开发工作室<br>Windows x64 · Qt "+QString(qVersion())+
            "<br><br><a href='https://frozenfreefall.github.io/lddev/'>工作室网站</a>　"
            "<a href='"+home+"'>项目主页</a><br><br>应用源码采用 Apache 2.0 许可。"
            "<br>第三方组件包括 Qt、FFmpeg 和可选的 whisper.cpp。");
        auto *licenses=about.addButton("组件说明",QMessageBox::ActionRole);
        about.addButton(QMessageBox::Ok);
        about.exec();
        if (about.clickedButton()==licenses) {
            QFile f(QCoreApplication::applicationDirPath()+"/THIRD_PARTY.md");
            if (f.open(QIODevice::ReadOnly)) {
                QDialog d(this);d.setWindowTitle("第三方组件");d.resize(635,475);
                auto *view=new QTextBrowser;
                view->setOpenExternalLinks(true);view->setMarkdown(QString::fromUtf8(f.readAll()));
                auto *col=new QVBoxLayout(&d);col->addWidget(view);d.exec();
            }
            else QDesktopServices::openUrl(QUrl(home+"/blob/main/THIRD_PARTY.md"));
        }
    });
}

void Editor::fitVideo() {
    if (project.clips.isEmpty()) return notice("请先添加视频或图片");
    QDialog d(this);d.setWindowTitle("横竖屏构图");
    auto *form=new QFormLayout(&d);
    auto *ratio=new QComboBox;
    ratio->addItem("竖屏 9:16",QSize(1080,1920));ratio->addItem("横屏 16:9",QSize(1920,1080));
    ratio->addItem("正方形 1:1",QSize(1080,1080));ratio->addItem("竖屏 3:4",QSize(1080,1440));
    ratio->addItem("原画布",QSize(project.width,project.height));
    auto *mode=new QComboBox;
    mode->addItems({"居中填满 · 边缘可能被裁切","完整显示 · 模糊背景","完整显示 · 工程底色","细节优先填满 · 按素材缩略图构图"});
    auto *where=new QComboBox;
    where->addItems({"主轨全部片段","当前选择的画面片段"});
    form->addRow("画布",ratio);form->addRow("策略",mode);form->addRow("应用范围",where);
    form->addRow(new QLabel("工程画布统一切换。对选定画面重置基础位置并调整缩放，保留运动轨迹。"));
    form->addRow(buttons(d));if (!d.exec()) return;
    auto p=project;
    const auto size=ratio->currentData().toSize();
    p.width=size.width();p.height=size.height();
    p.blurBackground=mode->currentIndex()==1;
    const auto selectionIds=selection();
    int changed=0;
    for (int i=0;i<p.clips.size();++i) {
        auto &c=p.clips[i];
        if (c.isAudio() || c.isText() || !editable(i) || (where->currentIndex()?!selectionIds.contains(i):c.track!=0)) continue;
        double aspect=c.media.width*(1-c.cropLeft-c.cropRight)/qMax(1.,c.media.height*(1-c.cropTop-c.cropBottom));
        const double r=aspect*p.height/p.width;
        const bool detail=mode->currentIndex()==3;
        const double scale=(!detail && mode->currentIndex())?1.:qMin(10.,qMax(r,1/qMax(.01,r)));
        const auto focus=detail?framingOffset(c,posters.value(c.media.path),double(p.width)/p.height):QPointF();
        for (auto &k:c.keys) {
            k.scale=qBound(.01,k.scale*scale/c.scale,10.);
            k.x=qBound(-5.,k.x-c.x+focus.x(),5.);k.y=qBound(-5.,k.y-c.y+focus.y(),5.);
        }
        c.x=focus.x();c.y=focus.y();c.scale=scale;++changed;
    }
    if (!changed) return notice("没有可调整的画面片段");
    change(p,selected,preview->position(),"已调整画布与构图");
}

void Editor::insertShape() {
    if (project.tracks[4].locked) return notice("请先解锁标题轨");
    QDialog d(this);d.setWindowTitle("图形标注");
    auto *form=new QFormLayout(&d);
    auto *kind=new QComboBox;
    kind->addItems({"箭头","圆形","矩形","线段","高亮区域"});
    auto *paint=new QPushButton("设置颜色");
    QColor color("#ffb02e");
    connect(paint,&QPushButton::clicked,&d,[&]{
        auto chosen=QColorDialog::getColor(color,&d);
        if (chosen.isValid()) {color=chosen;paint->setText(color.name());}
    });
    auto *width=new QSpinBox;width->setRange(1,40);width->setValue(8);
    form->addRow("形状",kind);form->addRow("线宽",width);form->addRow("颜色",paint);
    form->addRow(buttons(d));if (!d.exec()) return;
    Clip c;c.media={"",604800000,0,0,false,MediaKind::Text};c.track=4;c.caption=kind->currentText();
    c.startMs=preview->position();c.outMs=3000;c.textColor=color.name();
    c.fx["shape"]=kind->currentIndex()+1;c.fx["stroke"]=width->value();
    auto next=project;next.clips.append(c);
    change(next,int(next.clips.size())-1,c.startMs,"已添加图形，可在预览上拖动或用关键帧调整");
}
void Editor::addIntroOutro() {
    if (importing) return;
    auto path=QFileDialog::getOpenFileName(this,"选取已保存的片头或片尾",{},"工程模板 (*.lctpl *.lcproj)");
    if (path.isEmpty()) return;
    Project fragment;
    QString error;
    if (!fragment.load(path,error) || fragment.clips.isEmpty()) return void(QMessageBox::warning(this,"模板无效",error.isEmpty()?"模板没有片段":error));
    bool ok=false;
    const auto side=QInputDialog::getItem(this,"插入模板","插入位置",{"片头","片尾"},0,false,&ok);
    if (!ok) return;
    const bool head=side=="片头";
    const auto length=fragment.duration();
    if (fragment.mainDuration()!=length || (!head && project.duration()!=project.mainDuration()))
        return notice("请使片头片尾模板的主轨铺满全长；追加片尾时主工程也需主轨铺满。");
    Project p=project;
    if (head) {
        for (auto &c:p.clips) {
            if (p.tracks[c.track].locked) return notice("请先解锁会移动的片段");
            if (c.track) c.startMs+=length;
        }
        for (auto &m:p.markers) m+=length;
        if (p.rangeOut>p.rangeIn) {p.rangeIn+=length;p.rangeOut+=length;}
    }
    const auto at=head?0:project.duration();
    QHash<QString,QString> idMap;
    auto remap=[&](QString &id){if (!id.isEmpty()) {if (!idMap.contains(id)) idMap[id]=EditOps::newId();id=idMap.value(id);}};
    for (int i=9;i<fragment.tracks.size();++i)
        if (p.addTrack(fragment.trackKind(i),fragment.tracks[i].name)<0) return notice("工程轨道数已达上限");
    for (auto &c:fragment.clips) {
        if (c.track>=9) c.track+=int(project.tracks.size())-9;
        if (p.tracks[c.track].locked) return notice("请先解锁目标轨道");
        if (!c.isText() && p.mediaIndex(c.media.path)<0) p.library.append(c.media);
        if (c.track) c.startMs+=at;
        c.id=EditOps::newId();remap(c.groupId);remap(c.linkId);remap(c.compoundId);
    }
    const auto first=head?0:int(p.clips.size());
    p.clips=head?fragment.clips+p.clips:p.clips+fragment.clips;
    change(p,first,at,"已插入"+side);requestPosters();
}

void Editor::showGuide() {
    auto *d=new QDialog(this);d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle("从素材到成片");d->resize(730,620);
    auto *col=new QVBoxLayout(d);
    auto *text=new QTextBrowser;
    text->setOpenExternalLinks(true);
    QFile doc(QCoreApplication::applicationDirPath()+"/README.md");
    QString guide="# 开始剪辑\n\n1. Ctrl+I 导入本地文件，双击素材送到主轨，或右键预剪辑。\n"
        "2. 空格播放，方向键逐帧，Ctrl+B 分割。多轨项目可在「剪辑」中打开联动。\n"
        "3. 在「音画」里调整画面和声音。「文字」可识别、校对和导出字幕。\n"
        "4. Ctrl+S 保存工程，Ctrl+E 导出成片。移动工程前请打包素材。\n\n";
    if (doc.open(QIODevice::ReadOnly)) guide+=QString::fromUtf8(doc.readAll());
    text->setSearchPaths({QCoreApplication::applicationDirPath()});
    text->setMarkdown(guide);
    col->addWidget(text);
    auto *done=new QPushButton("开始剪辑");done->setObjectName("accent");col->addWidget(done);
    connect(done,&QPushButton::clicked,d,&QDialog::accept);d->show();
}
void Editor::checkUpdates() {
    auto *client=new QNetworkAccessManager(this);
    QNetworkRequest request(QUrl("https://api.github.com/repos/FrozenFreeFall/LumaCut/releases/latest"));
    request.setRawHeader("User-Agent","LumaCut-Desktop");
    request.setTransferTimeout(12000);
    auto *reply=client->get(request);
    notice("正在查询项目发布页…");
    connect(reply,&QNetworkReply::finished,this,[this,client,reply]{
        client->deleteLater();
        const auto json=QJsonDocument::fromJson(reply->readAll()).object();
        QString tag=json["tag_name"].toString();
        if (tag.startsWith('v',Qt::CaseInsensitive)) tag.remove(0,1);
        const auto latest=QVersionNumber::fromString(tag);
        if (reply->error()!=QNetworkReply::NoError || latest.isNull()) return notice("未获取到公开发布版本，请检查网络或项目发布页。");
        if (latest<=QVersionNumber::fromString(QCoreApplication::applicationVersion())) return notice("当前已是最新公开版本");
        if (QMessageBox::question(this,"发现更新",QString("可用版本 %1，打开发布页？").arg(latest.toString()))==QMessageBox::Yes)
            QDesktopServices::openUrl(QUrl(home+"/releases/latest"));
    });
}
void Editor::saveReport() {
    const auto path=saveAs(this,"导出诊断报告 · 日志可能包含本地路径，请在分享前检查","txt");
    if (path.isEmpty()) return;
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) return notice(out.errorString());
    QByteArray bytes=QString("LumaCut %1 | Qt %2 | %3\n%4x%5 @ %6 | clips %7 | tracks %8\nFFmpeg %9 | FFprobe %10\n")
        .arg(QCoreApplication::applicationVersion(),qVersion(),QSysInfo::prettyProductName())
        .arg(project.width).arg(project.height).arg(project.fps).arg(project.clips.size()).arg(project.tracks.size())
        .arg(!toolPath("ffmpeg").isEmpty()).arg(!toolPath("ffprobe").isEmpty()).toUtf8();
    QDir dir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/Logs");
    auto files=dir.entryInfoList({"LumaCut-*.log","crash-*.txt"},QDir::Files|QDir::NoSymLinks,QDir::Time);
    for (int i=0;i<qMin(4,int(files.size()));++i) {
        QFile f(files[i].absoluteFilePath());if (!f.open(QIODevice::ReadOnly)) continue;
        f.seek(qMax<qint64>(0,f.size()-128*1024));
        bytes+="\n"+files[i].fileName().toUtf8()+"\n"+f.readAll();
    }
    if (out.write(bytes)!=bytes.size() || !out.commit()) return notice(out.errorString());
    notice("诊断报告已保存到本地，未上传");
}
void Editor::feedback() {
    if (QMessageBox::question(this,"问题反馈","打开 GitHub 问题页面？请说明复现步骤、预期和实际表现。诊断日志不会自动上传。")==QMessageBox::Yes)
        QDesktopServices::openUrl(QUrl(home+"/issues/new"));
}
