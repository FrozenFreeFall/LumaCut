#include "AVTools.h"
#include "MediaReader.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QVBoxLayout>
#include <QElapsedTimer>
#include <QApplication>
#include <algorithm>
#include <cmath>

namespace {
class RegionCanvas final: public QWidget {
public:
    QImage frame;
    QRectF region{.33,.33,.34,.34};
    QPolygonF polygon;
    int tool=0;
    QPointF anchor;
    QRectF display() const {
        auto size=QSizeF(frame.size()).scaled(this->size(),Qt::KeepAspectRatio);
        return QRectF((width()-size.width())/2,(height()-size.height())/2,size.width(),size.height());
    }
    QPointF normalized(QPointF p) const {
        const auto area=display();
        return {qBound(0.,(p.x()-area.left())/area.width(),1.),
                qBound(0.,(p.y()-area.top())/area.height(),1.)};
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(),QColor("#101115"));
        p.setRenderHints(QPainter::Antialiasing|QPainter::SmoothPixmapTransform);
        const auto bounds=display();
        p.drawImage(bounds,frame);
        p.translate(bounds.topLeft());
        p.scale(bounds.width(),bounds.height());
        QPen outline(QColor("#55ffcd"));
        outline.setWidth(2);outline.setCosmetic(true);
        p.setPen(outline);p.setBrush(QColor(75,235,180,50));
        if(tool==3) {
            p.drawPolygon(polygon);
            for(auto v:std::as_const(polygon)) p.drawEllipse(v,4./bounds.width(),4./bounds.height());
        } else if(tool==2) p.drawEllipse(region);
        else p.drawRect(region);
    }
    void mousePressEvent(QMouseEvent *event) override {
        if(!display().contains(event->position())) return;
        anchor=normalized(event->position());
        if (tool==3) {
            if(event->button()==Qt::RightButton) {
                if(!polygon.isEmpty()) polygon.removeLast();
            } else if(polygon.size()<128) polygon.append(anchor);
            update();
        }
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if(!(event->buttons()&Qt::LeftButton)) return;
        if(tool==3) {
            const auto p=normalized(event->position());
            if(polygon.size()<128 && !polygon.isEmpty() && QLineF(polygon.last(),p).length()>.022) {
                polygon.append(p);update();
            }
            return;
        }
        auto r=QRectF(anchor,normalized(event->position())).normalized();
        if(r.width()>=.02&&r.height()>=.02) region=r;
        update();
    }
};

QStringList source(const Clip &clip,qint64 ms) {
    QStringList args{"-nostdin","-hide_banner","-loglevel","error","-protocol_whitelist","file,pipe"};
    if(!clip.isImage()) args<<"-ss"<<QString::number(ms/1000.,'f',4);
    args<<"-i"<<clip.media.path<<"-map"<<"0:V:0"<<"-an";
    return args;
}
QString geometry(const Clip &clip) {
    QString vf=QString("crop=iw*%1:ih*%2:iw*%3:ih*%4,")
        .arg(1-clip.cropLeft-clip.cropRight).arg(1-clip.cropTop-clip.cropBottom).arg(clip.cropLeft).arg(clip.cropTop);
    if(clip.flipH) vf+="hflip,";
    if(clip.flipV) vf+="vflip,";
    return vf;
}

QImage snapshot(const Clip &clip,qint64 ms) {
    auto args=source(clip,ms);
    args<<"-vf"<<geometry(clip)+"scale=w='min(960,iw)':h=-2"<<"-frames:v"<<"1"
        <<"-f"<<"image2pipe"<<"-vcodec"<<"png"<<"pipe:1";
    QProcess proc;
    proc.start(toolPath("ffmpeg"),args);
    if(!proc.waitForFinished(8000)) {proc.kill();proc.waitForFinished();return {};}
    return QImage::fromData(proc.readAllStandardOutput(),"PNG");
}

constexpr int width=192,height=108;
using Bytes=const unsigned char *;
// Adjacent-frame block matching, with a coarse search followed by a
// pixel-accurate refinement. The original area is never expanded by drift.
QPoint match(Bytes prev,Bytes current,QPoint old,QSize half) {
    const int w=half.width(), h=half.height();
    QPoint best=old;
    double bestScore=1e12;
    auto search=[&](QPoint centre,int radius,int step) {
        for(int y=qMax(h,centre.y()-radius);y<=qMin(height-1-h,centre.y()+radius);y+=step)
        for(int x=qMax(w,centre.x()-radius);x<=qMin(width-1-w,centre.x()+radius);x+=step) {
            int delta=0;
            for(int j=-h;j<=h;j+=2) {
                auto a=prev+(old.y()+j)*width+old.x();
                auto b=current+(y+j)*width+x;
                for(int i=-w;i<=w;i+=2) delta+=qAbs(int(a[i])-int(b[i]));
            }
            const double score=delta+double((QPoint(x,y)-old).manhattanLength())*.5;
            if(score<bestScore) {bestScore=score;best=QPoint(x,y);}
        }
    };
    search(old,20,2);
    search(best,2,1);
    return best;
}
QVariantList follow(QWidget *parent,const Clip &clip,qint64 from,const QRectF &rect) {
    // Sample in source time. Limit memory and expression size for long clips.
    const auto duration=clip.outMs-from;
    if(duration<50) return {};
    const double rate=qMin(12.,255000./duration);
    auto args=source(clip,from);
    args<<"-vf"<<geometry(clip)+QString("fps=%1,scale=%2:%3:flags=area,format=gray").arg(rate,0,'f',7).arg(width).arg(height)
        <<"-t"<<QString::number(duration/1000.,'f',4)<<"-frames:v"<<"256"<<"-f"<<"rawvideo"<<"pipe:1";
    QProgressDialog progress("正在匹配相邻帧中的选区…","取消",0,100,parent);
    progress.setWindowModality(Qt::WindowModal);progress.setMinimumDuration(0);
    QProcess proc;
    proc.start(toolPath("ffmpeg"),args);
    QElapsedTimer elapsed;elapsed.start();
    QByteArray data;
    while(proc.state()!=QProcess::NotRunning) {
        proc.waitForReadyRead(50);
        data+=proc.readAllStandardOutput();
        progress.setValue(qMin(99,int(data.size()*100000./(width*height*rate*duration))));
        QApplication::processEvents();
        if(progress.wasCanceled()||elapsed.elapsed()>120000) {proc.kill();proc.waitForFinished();return {};}
    }
    data+=proc.readAllStandardOutput();
    if(proc.exitCode()!=0||data.size()<2*width*height) return {};
    QSize half(qBound(3,qRound(width*rect.width()/2),20),qBound(3,qRound(height*rect.height()/2),18));
    QPoint pos(qBound(half.width(),qRound(width*rect.center().x()),width-1-half.width()),
               qBound(half.height(),qRound(height*rect.center().y()),height-1-half.height()));
    auto frame=reinterpret_cast<Bytes>(data.constData());
    QVariantList points;
    for(int i=0;i<data.size()/(width*height);++i,frame+=width*height) {
        if(i) pos=match(frame-width*height,frame,pos,half);
        points.append(QVariant(QVariantList{from+qRound64(i*1000./rate),double(pos.x())/width,double(pos.y())/height}));
    }
    return points;
}
}

bool editRegion(QWidget *parent,Clip &clip,qint64 cursor,bool trackOnly) {
    const qint64 pos=clip.freeze?clip.inMs:qBound(clip.inMs,clip.reverse?clip.outMs-1-qRound64(cursor*clip.speed):
                                                  clip.inMs+qRound64(cursor*clip.speed),clip.outMs-1);
    auto frame=snapshot(clip,pos);
    if(frame.isNull() && pos>0) frame=snapshot(clip,qMax<qint64>(0,pos-120));
    if(frame.isNull()) {
        QMessageBox::warning(parent,"无法读取画面","请确认原片在线并选择可解码的时间点。");return false;
    }
    QDialog dialog(parent);
    dialog.setWindowTitle("选区 · 裁剪和镜像后的原始画面");
    auto *layout=new QVBoxLayout(&dialog);
    auto *mode=new QComboBox;
    mode->addItems({"局部马赛克","矩形蒙版","椭圆蒙版","自绘多边形蒙版"});
    mode->setCurrentIndex(clip.mask=="polygon"?3:clip.mask=="circle"?2:clip.mask=="rect"?1:0);
    auto *canvas=new RegionCanvas;
    canvas->frame=frame;
    canvas->tool=mode->currentIndex();
    canvas->setMinimumSize(400,225);
    const double w=clip.fx.value("regionW",.35).toDouble(),h=clip.fx.value("regionH",.35).toDouble();
    canvas->region=QRectF(clip.fx.value("regionX",.5).toDouble()-w/2,clip.fx.value("regionY",.5).toDouble()-h/2,w,h);
    for(const auto &p:clip.fx.value("polygon").toList()) {
        auto xy=p.toList();if(xy.size()==2) canvas->polygon<<QPointF(xy[0].toDouble(),xy[1].toDouble());
    }
    auto *tracking=new QCheckBox("从当前帧跟踪到片尾 · 适合短镜头，请逐段核查遮挡及快速移动");
    auto *clear=new QPushButton("清除顶点");
    auto update=[&]{
        canvas->tool=mode->currentIndex();
        canvas->update();
        clear->setEnabled(canvas->tool==3);
        tracking->setEnabled(canvas->tool!=3&&!clip.isImage()&&!clip.freeze&&!clip.reverse);
    };
    QObject::connect(mode,&QComboBox::currentIndexChanged,&dialog,update);
    QObject::connect(clear,&QPushButton::clicked,&dialog,[&]{canvas->polygon.clear();canvas->update();});
    update();
    if(trackOnly) {
        mode->setCurrentIndex(0);
        mode->hide();clear->hide();
        tracking->setChecked(true);
        dialog.setWindowTitle("框选需要跟随的物体");
    }
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("应用选区");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    auto *row=new QHBoxLayout;
    row->addWidget(mode,1);row->addWidget(clear);layout->addLayout(row);
    layout->addWidget(new QLabel(trackOnly?"拖动选框覆盖需要跟随的目标。从当前帧开始匹配运动，生成叠加层的位置关键帧。":
                                          "拖动框选。多边形模式左键增加顶点，右键撤回。应用后会替换原跟踪路径。"));
    layout->addWidget(canvas,1);layout->addWidget(tracking);layout->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
        if(canvas->tool==3 && canvas->polygon.size()<3) {
            QMessageBox::information(&dialog,"绘制蒙版","请至少添加三个顶点。");return;
        }
        dialog.accept();
    });
    dialog.resize(800,600);
    if(!dialog.exec()) return false;
    const auto region=canvas->region;
    QVariantList path;
    if(trackOnly || (tracking->isEnabled()&&tracking->isChecked())) {
        path=follow(parent,clip,pos,region);
        if(path.size()<2) {
            QMessageBox::information(parent,"未产生跟踪结果","跟踪已取消或帧数不足，保留已有设置。");return false;
        }
    }
    clip.fx.remove("tracking");
    if(!path.isEmpty()) clip.fx.insert("tracking",path);
    clip.fx["region"]=canvas->tool!=3;
    clip.fx["regionX"]=region.center().x();clip.fx["regionY"]=region.center().y();
    clip.fx["regionW"]=region.width();clip.fx["regionH"]=region.height();
    clip.mask=QStringList{"","rect","circle","polygon"}.at(canvas->tool);
    if(canvas->tool==0 && clip.mosaic==0) clip.mosaic=18;
    if(canvas->tool!=0) clip.mosaic=0;
    if(canvas->tool==3) {
        QVariantList vertices;
        for(auto p:std::as_const(canvas->polygon)) vertices.append(QVariant(QVariantList{p.x(),p.y()}));
        clip.fx["polygon"]=vertices;
    }
    return true;
}

bool AVAnalysis::applyTrack(Project &p,int source,int follower,const QVariantList &points) {
    const auto &clip=p.clips.at(source);
    const auto &target=p.clips.at(follower);
    const qint64 offset=p.startOf(source)-p.startOf(follower);
    if(clip.reverse || !clip.media.width || !clip.media.height || points.size()<2) return false;
    const double aspect=clip.media.width*(1-clip.cropLeft-clip.cropRight)/
                        (clip.media.height*(1-clip.cropTop-clip.cropBottom));
    const double canvas=double(p.width)/p.height;
    const double width=qMin(1.,aspect/canvas),height=qMin(1.,canvas/aspect);
    QMap<qint64,Keyframe> keyMap;
    for(auto k:target.keys) keyMap.insert(k.ms,k);
    int placed=0;
    for(const auto &point:points) {
        const auto item=point.toList();
        if(item.size()!=3) continue;
        const qint64 cursor=qRound64((item[0].toLongLong()-clip.inMs)/clip.speed);
        const auto t=cursor+offset;
        if(t<0||t>=target.duration()) continue;
        const auto state=clip.at(cursor);
        const double dx=(item[1].toDouble()-.5)*width*state.scale*p.width;
        const double dy=(item[2].toDouble()-.5)*height*state.scale*p.height;
        const double angle=qDegreesToRadians(state.rotation);
        auto key=target.at(t);
        key.ms=t;
        key.x=qBound(-5.,state.x+(dx*std::cos(angle)-dy*std::sin(angle))/p.width,5.);
        key.y=qBound(-5.,state.y+(dx*std::sin(angle)+dy*std::cos(angle))/p.height,5.);
        key.easing.clear();
        keyMap.insert(t,key);
        ++placed;
    }
    if(placed<2||keyMap.size()>512) return false;
    p.clips[follower].keys=keyMap.values();
    return true;
}
