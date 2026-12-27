#include "Grading.h"
#include "GradingKernel.h"
#include "Editor.h"
#include "Preview.h"
#include "Exporter.h"
#include "MediaReader.h"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProgressDialog>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <algorithm>

namespace grading {

QImage frame(const Project &p,qint64 time,QString &error,std::function<bool()> cancelled) {
    error.clear();
    if (time<0 || time>=p.duration()) {error="请将播放头置于工程时间范围内";return {};}
    const auto ffmpeg=toolPath("ffmpeg");
    if (ffmpeg.isEmpty()) {error="缺少 ffmpeg";return {};}
    QTemporaryDir temp;
    if (!temp.isValid()) {error=temp.errorString();return {};}
    const auto path=temp.filePath("sample.png");
    ExportOptions o;
    const auto factor=qMin(1.,960./qMax(p.width,p.height));
    o.width=qMax(2,int(p.width*factor/2)*2);o.height=qMax(2,int(p.height*factor/2)*2);
    o.fps=p.fps;o.startMs=time;o.endMs=qMin(p.duration(),time+qRound64(1000./p.fps));
    Exporter render;
    QEventLoop loop;
    bool done=false;
    QObject::connect(&render,&Exporter::finished,&loop,[&](bool ok,const QString &message) {
        if (!ok) error=message;
        done=true;
        loop.quit();
    });
    QTimer timer;
    if (cancelled) {
        QObject::connect(&timer,&QTimer::timeout,&loop,[&] {
            if (cancelled()) {timer.stop();render.cancel();}
        });
        timer.start(80);
    }
    render.start(p,path,ffmpeg,o);
    if (!done) loop.exec();
    if (!error.isEmpty()) return {};
    const QImage image(path);
    if (image.isNull()) error="示波器采样帧读取失败";
    return image;
}

Scope scope(const QImage &input,const QString &kind) {
    if (input.isNull()) return {};
    const auto image=input.convertToFormat(QImage::Format_RGB32);
    const bool vector=kind=="vectorscope",hist=kind=="histogram";
    const int n=image.width()*image.height();
    std::array<std::array<int,256>,3> bins{};
    const int w=vector?400:672,h=400;
    QVector<int> density(w*h);
    int black=0,white=0,low=255,high=0,maximum=0;
    double sum=0;
    auto point=[=](int r,int b,double y) {
        const double cb=(b-y)/(255*1.8556),cr=(r-y)/(255*1.5748);
        return QPointF((.5+cb)*(w-1),(.5-cr)*(h-1));
    };
    for (int y=0;y<image.height();++y) {
        const auto row=reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x=0;x<image.width();++x) {
            const int r=qRed(row[x]),g=qGreen(row[x]),b=qBlue(row[x]);
            const auto luma=.2126*r+.7152*g+.0722*b;
            const int value=qRound(luma);
            low=qMin(low,value);high=qMax(high,value);sum+=luma;
            if (value==0) ++black;
            if (value==255) ++white;
            if (hist) {
                maximum=qMax(maximum,++bins[0][r]);
                maximum=qMax(maximum,++bins[1][g]);
                maximum=qMax(maximum,++bins[2][b]);
            } else {
                const QPoint pos=vector?point(r,b,luma).toPoint():
                    QPoint(x*(w-1)/qMax(1,image.width()-1),qRound((255.-luma)*(h-1)/255.));
                const auto index=qBound(0,pos.y(),h-1)*w+qBound(0,pos.x(),w-1);
                maximum=qMax(maximum,++density[index]);
            }
        }
    }
    Scope result;
    result.stats={{"samples",n},{"minY",low},{"maxY",high},{"meanY",sum/n},{"black",black},{"white",white}};
    result.chart=QImage(800,512,QImage::Format_RGB32);
    result.chart.fill(QColor("#10161d"));
    QPainter paint(&result.chart);
    paint.setRenderHint(QPainter::Antialiasing);
    QFont font=paint.font();font.setPixelSize(15);paint.setFont(font);
    const int left=(800-w)/2;
    paint.setPen(QColor("#d9ecee"));
    paint.drawText(36,30,(vector?"Cb / Cr    ":hist?"RGB    ":"Y'    ")+QString("Rec. 709   ·   %1 × %2").arg(image.width()).arg(image.height()));
    paint.drawText(36,487,QString("Y'    %1 – %2      Mean    %3      Black    %4%      White    %5%")
                   .arg(low).arg(high).arg(sum/n,0,'f',1).arg(100.*black/n,0,'f',2).arg(100.*white/n,0,'f',2));
    paint.translate(left,48);
    paint.setPen(QColor("#364653"));
    if (vector) {
        for (int i=1;i<=4;++i) paint.drawEllipse(QPoint(w/2,h/2),w*i/8,h*i/8);
        paint.drawLine(w/2,0,w/2,h);paint.drawLine(0,h/2,w,h/2);
        const QStringList names{"R","Y","G","C","B","M"};
        for (int i=0;i<6;++i) {
            const auto c=QColor::fromHsv(i*60,255,191);
            const auto pos=point(c.red(),c.blue(),.2126*c.red()+.7152*c.green()+.0722*c.blue());
            paint.setPen(c.lighter(125));paint.drawRect(QRectF(pos-QPointF(6,6),QSizeF(12,12)));
            paint.drawText(pos+QPointF(9,4),names[i]);
        }
    } else {
        for (int i=0;i<=4;++i) {
            paint.setPen(QColor("#364653"));
            paint.drawLine(0,h*i/4,w,h*i/4);paint.drawLine(w*i/4,0,w*i/4,h);
            paint.setPen(QColor("#92a7b9"));
            if (!hist) paint.drawText(-44,h*i/4+5,QString::number(100-i*25)+"%");
            else paint.drawText(w*i/4-7,h+18,QString::number(qRound(i*255./4)));
        }
    }
    paint.setCompositionMode(QPainter::CompositionMode_Plus);
    const double gain=1./std::log1p(maximum);
    if (hist) {
        const QColor colors[3]={{246,68,68},{54,215,98},{42,109,251}};
        for (int i=0;i<3;++i) {
            QPainterPath path;
            path.moveTo(0,h);
            for (int j=0;j<256;++j) path.lineTo(j*(w-1)/255.,(h-1)*(1.-std::log1p(bins[i][j])*gain));
            path.lineTo(w-1,h);
            paint.setPen(QPen(colors[i],1.5));
            auto c=colors[i];c.setAlpha(72);paint.setBrush(c);paint.drawPath(path);
        }
    } else {
        QImage trace(w,h,QImage::Format_ARGB32);
        trace.fill(Qt::transparent);
        for (int i=0;i<density.size();++i) if (density[i])
            trace.setPixel(i%w,i/w,qRgba(109,238,212,qBound(0,qRound(45+210*std::log1p(density[i])*gain),255)));
        paint.drawImage(0,0,trace);
    }
    paint.end();
    return result;
}
} // namespace grading
namespace {
using namespace grading;

class CurveEditor final : public QWidget {
public:
    Curve *points=nullptr;
    QColor color;
    std::function<void()> changed;
    explicit CurveEditor(QWidget *parent):QWidget(parent) {
        setMinimumSize(298,236);setCursor(Qt::CrossCursor);
    }
private:
    int dragging=-1;
    QRectF box() const {return QRectF(rect()).adjusted(12,12,-12,-12);}
    QPointF map(QPointF p) const {const auto b=box();return {b.left()+p.x()*b.width(),b.bottom()-p.y()*b.height()};}
    QPointF unmap(QPointF p) const {
        const auto b=box();
        return {qBound(0.,(p.x()-b.left())/b.width(),1.),qBound(0.,(b.bottom()-p.y())/b.height(),1.)};
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(),QColor("#111822"));
        p.setPen(QColor("#32414e"));
        for (int i=0;i<=4;++i) {
            p.drawLine(map({i*.25,0}),map({i*.25,1}));
            p.drawLine(map({0,i*.25}),map({1,i*.25}));
        }
        p.setPen(QPen(QColor("#72919d"),1,Qt::DashLine));p.drawLine(map({0,0}),map({1,1}));
        if (!points) return;
        p.setPen(QPen(color,2));p.setBrush(QColor("#111822"));
        for (int i=1;i<points->size();++i) p.drawLine(map(points->at(i-1)),map(points->at(i)));
        for (auto pt:*points) p.drawEllipse(map(pt),4.,4.);
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (!points) return;
        const auto pos=e->position();
        const auto point=unmap(pos);
        for (int i=0;i<points->size();++i) {
            if ((map(points->at(i))-pos).manhattanLength()>12) continue;
            if (e->button()==Qt::RightButton) {
                if (i>0 && i<points->size()-1) {points->removeAt(i);update();changed();}
            } else dragging=i;
            return;
        }
        if (points->size()>=32 || e->button()!=Qt::LeftButton) return;
        for (int i=1;i<points->size();++i)
            if (point.x()>points->at(i-1).x()+.005 && point.x()<points->at(i).x()-.005) {
                points->insert(i,point);dragging=i;update();changed();return;
            }
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (!points || dragging<0 || dragging>=points->size()) return;
        auto pt=unmap(e->position());
        const int i=dragging;
        if (!i || i==points->size()-1) pt.setX(points->at(i).x());
        else pt.setX(qBound(points->at(i-1).x()+1e-8,pt.x(),points->at(i+1).x()-1e-8));
        (*points)[i]=pt;update();changed();
    }
    void mouseReleaseEvent(QMouseEvent *) override {dragging=-1;}
};

class Wheel final : public QWidget {
public:
    RGB *color=nullptr;
    std::function<void()> changed;
    explicit Wheel(QWidget *parent):QWidget(parent),disk(172,172,QImage::Format_ARGB32) {
        setFixedSize(184,184);setCursor(Qt::CrossCursor);
        disk.fill(Qt::transparent);
        for (int y=0;y<172;++y) for (int x=0;x<172;++x) {
            const auto dx=x-85.5,dy=85.5-y;
            const auto d=std::hypot(dx,dy)/86.;
            if (d>1) continue;
            disk.setPixelColor(x,y,QColor::fromHsvF(hue(dx,dy),d,.85));
        }
    }
private:
    QImage disk;
    static double hue(double x,double y) {return std::fmod(std::atan2(y,x)/6.283185307179586+1.,1.);}
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.drawImage(6,6,disk);
        if (!color) return;
        const auto &a=*color;
        const auto spread=*std::max_element(a.begin(),a.end())-*std::min_element(a.begin(),a.end());
        const auto c=QColor::fromRgbF((a[0]+1.)/2,(a[1]+1.)/2,(a[2]+1.)/2);
        const double angle=c.hsvHueF()*6.283185307179586;
        const double radius=86*qMin(1.,spread/.5);
        const QPointF pos{92+radius*std::cos(angle),92-radius*std::sin(angle)};
        p.setPen(QPen(Qt::black,4));p.drawEllipse(pos,6.,6.);p.setPen(QPen(Qt::white,2));p.drawEllipse(pos,6.,6.);
    }
    void sample(QMouseEvent *e) {
        if (!color) return;
        const auto pos=e->position()-QPointF(92,92);
        const auto scale=e->buttons().testFlag(Qt::RightButton)?0.:qMin(1.,std::hypot(pos.x(),pos.y())/86.)*.5;
        const auto c=QColor::fromHsvF(hue(pos.x(),-pos.y()),1.,1.).toRgb();
        const auto mean=(c.redF()+c.greenF()+c.blueF())/3.;
        *color={(c.redF()-mean)*scale,(c.greenF()-mean)*scale,(c.blueF()-mean)*scale};
        update();changed();
    }
    void mousePressEvent(QMouseEvent *e) override {sample(e);}
    void mouseMoveEvent(QMouseEvent *e) override {sample(e);}
};

// Preview the selected grade on a reduced, ungraded reference. The separate
// scope viewer always renders the complete timeline through Exporter.
QImage previewImage(QImage image,const Grade &grade) {
    image=image.convertToFormat(QImage::Format_RGB32);
    for (int y=0;y<image.height();++y) {
        const auto row=reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x=0;x<image.width();++x) {
            const auto q=row[x];
            const auto v=grade.apply({qRed(q)/255.,qGreen(q)/255.,qBlue(q)/255.});
            row[x]=qRgb(qRound(v[0]*255),qRound(v[1]*255),qRound(v[2]*255));
        }
    }
    return image;
}

QComboBox *scopeSelector(QWidget *parent) {
    auto box=new QComboBox(parent);
    box->addItem("亮度波形","waveform");box->addItem("RGB 直方图","histogram");box->addItem("矢量图","vectorscope");
    return box;
}

bool gradeDialog(QWidget *parent,Clip &clip,const QImage &image) {
    Grade grade;
    if (!grade.read(QJsonObject::fromVariantMap(clip.fx.value("grade").toMap())).isEmpty()) return false;
    for (auto &curve:grade.curves) if (curve.isEmpty()) curve={{0,0},{1,1}};
    QDialog dlg(parent);dlg.setWindowTitle("高级调色");
    auto root=new QVBoxLayout(&dlg);
    auto body=new QHBoxLayout;root->addLayout(body);
    auto tabs=new QTabWidget;body->addWidget(tabs);
    auto preview=new QVBoxLayout;body->addLayout(preview);
    auto screen=new QLabel(&dlg);screen->setAlignment(Qt::AlignCenter);screen->setFixedSize(360,202);
    auto chart=new QLabel(&dlg);chart->setFixedSize(360,230);
    auto kind=scopeSelector(&dlg);
    preview->addWidget(screen);preview->addWidget(kind);preview->addWidget(chart);
    preview->addWidget(new QLabel("近似预览，合成后请用示波器核对。"));
    QTimer refresh;refresh.setSingleShot(true);
    auto schedule=[&]{refresh.start(45);};
    const auto sample=image.scaled(360,202,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    QObject::connect(&refresh,&QTimer::timeout,&dlg,[&] {
        auto changed=previewImage(sample,grade);
        screen->setPixmap(QPixmap::fromImage(changed));
        auto graph=scope(changed,kind->currentData().toString());
        chart->setPixmap(QPixmap::fromImage(graph.chart.scaled(chart->size(),Qt::KeepAspectRatio,Qt::SmoothTransformation)));
    });
    QObject::connect(kind,&QComboBox::currentIndexChanged,&dlg,schedule);

    auto page=new QWidget;tabs->addTab(page,"RGB 曲线");
    auto layout=new QVBoxLayout(page);
    auto combo=new QComboBox;combo->addItems({"总曲线","红","绿","蓝"});layout->addWidget(combo);
    auto curve=new CurveEditor(page);layout->addWidget(curve,1);
    auto choose=[&](int i) {
        static const QColor inks[]={"#e6eef3","#ff7769","#62e593","#65b4ff"};
        curve->color=inks[i];curve->points=&grade.curves[i];curve->update();
    };
    choose(0);curve->changed=schedule;
    QObject::connect(combo,&QComboBox::currentIndexChanged,&dlg,choose);
    layout->addWidget(new QLabel("单击添加控制点，拖动调整，右键移除。"));
    auto clear=new QPushButton("重置当前曲线");layout->addWidget(clear);
    QObject::connect(clear,&QPushButton::clicked,&dlg,[&]{*curve->points={{0,0},{1,1}};curve->update();schedule();});

    auto wheelPage=new QWidget;tabs->addTab(wheelPage,"色轮");
    auto wheels=new QVBoxLayout(wheelPage);
    auto region=new QComboBox;region->addItems({"阴影","中间调","高光"});wheels->addWidget(region);
    auto wheel=new Wheel(wheelPage);wheels->addWidget(wheel,0,Qt::AlignCenter);
    wheels->addWidget(new QLabel("拖动改变色偏，右键复位。"));
    auto offsets=new QFormLayout;wheels->addLayout(offsets);
    std::array<QDoubleSpinBox *,3> controls{};
    auto numbers=[&] {
        for (int i=0;i<3;++i) {
            const QSignalBlocker block(controls[i]);
            controls[i]->setValue(wheel->color->at(i));
        }
        schedule();
    };
    for (int i=0;i<3;++i) {
        auto input=controls[i]=new QDoubleSpinBox;input->setRange(-1,1);input->setDecimals(3);input->setSingleStep(.01);
        offsets->addRow(QStringList{"红","绿","蓝"}[i],input);
        QObject::connect(input,&QDoubleSpinBox::valueChanged,&dlg,[&,i](double value){
            wheel->color->at(i)=value;wheel->update();schedule();
        });
    }
    auto selectWheel=[&](int i){wheel->color=&grade.wheels[i];wheel->update();numbers();};
    wheel->changed=numbers;selectWheel(0);
    QObject::connect(region,&QComboBox::currentIndexChanged,&dlg,selectWheel);
    wheels->addStretch();

    auto hslPage=new QWidget;tabs->addTab(hslPage,"HSL");
    auto bands=new QVBoxLayout(hslPage);
    auto band=new QComboBox;bands->addWidget(band);
    auto row=new QHBoxLayout;bands->addLayout(row);
    auto add=new QPushButton("添加色域");auto remove=new QPushButton("移除色域");
    row->addWidget(add);row->addWidget(remove);
    auto values=new QFormLayout;bands->addLayout(values);
    const QStringList titles{"中心色相 °","半宽 °","色相偏移 °","饱和度","明度"};
    const double lo[]={0,5,-180,-1,-1},hi[]={360,180,180,1,1};
    const std::array<double Band::*,5> fields{&Band::center,&Band::width,&Band::hue,&Band::saturation,&Band::lightness};
    std::array<QDoubleSpinBox *,5> inputs{};
    for (int i=0;i<5;++i) {
        auto number=inputs[i]=new QDoubleSpinBox;
        number->setRange(lo[i],hi[i]);number->setSingleStep(i<3?1.:.02);
        values->addRow(titles[i],number);
        QObject::connect(number,&QDoubleSpinBox::valueChanged,&dlg,[&,i](double v){
            if (band->currentIndex()<0) return;
            grade.bands[band->currentIndex()].*fields[i]=v;schedule();
        });
    }
    auto selectBand=[&](int index) {
        for (int i=0;i<5;++i) {
            const QSignalBlocker block(inputs[i]);inputs[i]->setEnabled(index>=0);
            if (index>=0) inputs[i]->setValue(grade.bands[index].*fields[i]);
        }
        add->setEnabled(grade.bands.size()<12);remove->setEnabled(index>=0);schedule();
    };
    auto reload=[&](int index) {
        const QSignalBlocker block(band);band->clear();
        for (int i=0;i<grade.bands.size();++i) band->addItem(QString("色域 %1").arg(i+1));
        band->setCurrentIndex(index);selectBand(index);
    };
    QObject::connect(band,&QComboBox::currentIndexChanged,&dlg,selectBand);
    QObject::connect(add,&QPushButton::clicked,&dlg,[&]{grade.bands.append(Band{});reload(grade.bands.size()-1);});
    QObject::connect(remove,&QPushButton::clicked,&dlg,[&]{
        const auto i=band->currentIndex();grade.bands.removeAt(i);reload(qMin(i,int(grade.bands.size())-1));
    });
    reload(grade.bands.isEmpty()?-1:0);
    bands->addWidget(new QLabel("以中心色相为准，向两边平滑减弱。"));bands->addStretch();
    auto settings=new QHBoxLayout;root->addLayout(settings);
    auto mix=new QDoubleSpinBox;mix->setRange(0,1);mix->setSingleStep(.05);mix->setValue(grade.strength);
    settings->addWidget(new QLabel("调色强度"));settings->addWidget(mix);
    QObject::connect(mix,&QDoubleSpinBox::valueChanged,&dlg,[&](double value){grade.strength=value;schedule();});
    auto blur=new QSpinBox;blur->setRange(0,16);blur->setValue(clip.fx.value("motionBlur").toInt());
    settings->addWidget(new QLabel("运动模糊帧数（0–1 关闭）"));settings->addWidget(blur);
    auto buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dlg,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);root->addWidget(buttons);
    schedule();
    if (dlg.exec()!=QDialog::Accepted) return false;
    const auto data=grade.write();
    if (data.isEmpty()) clip.fx.remove("grade");else clip.fx["grade"]=data.toVariantMap();
    if (blur->value()<2) clip.fx.remove("motionBlur");else clip.fx["motionBlur"]=blur->value();
    return true;
}
QImage extract(Editor *editor,const Project &p,qint64 time,QString &error) {
    QProgressDialog busy("正在渲染参考帧…","取消",0,0,editor);
    busy.setWindowModality(Qt::ApplicationModal);
    busy.setMinimumDuration(150);
    auto image=frame(p,time,error,[&]{return busy.wasCanceled();});
    return busy.wasCanceled()?QImage{}:image;
}
} // namespace

void installGrading(Editor *editor,QMenu *menu) {
    menu->addAction("高级调色…",editor,[editor] {
        const int i=editor->selected;
        auto next=editor->project;
        if (i<0 || i>=next.clips.size()) {editor->notice("先选择画面片段或调整层");return;}
        auto &clip=next.clips[i];
        if (next.tracks[clip.track].locked || clip.isAudio() || (clip.isText() && !clip.fx.value("adjustment").toBool())) {
            editor->notice("请选择未锁定的画面片段或调整层");return;
        }
        editor->preview->pause();
        const auto revision=editor->liveRevision;
        const auto start=next.startOf(i);
        const auto time=qBound(start,editor->preview->position(),start+clip.duration()-1);
        auto reference=next;
        reference.clips[i].fx.remove("grade");
        reference.clips[i].fx.remove("motionBlur");
        QString error;
        const auto sample=extract(editor,reference,time,error);
        if (sample.isNull()) {editor->notice(error);return;}
        if (gradeDialog(editor,clip,sample)) {
            if (editor->liveRevision!=revision) {editor->notice("工程已有变动，请重新打开调色面板");return;}
            editor->change(next,i,time,"高级调色");
        }
    });
    menu->addAction("示波器…",editor,[editor] {
        editor->preview->pause();
        const auto project=editor->project;
        const auto time=qMin(editor->preview->position(),project.duration()-1);
        QString error;
        const auto sample=extract(editor,project,time,error);
        if (sample.isNull()) {editor->notice(error);return;}
        QDialog dlg(editor);dlg.setWindowTitle("时间线示波器 · "+timeCode(time));
        auto layout=new QVBoxLayout(&dlg);
        auto combo=scopeSelector(&dlg);layout->addWidget(combo);
        auto view=new QLabel;layout->addWidget(view);
        auto show=[&]{view->setPixmap(QPixmap::fromImage(scope(sample,combo->currentData().toString()).chart));};
        QObject::connect(combo,&QComboBox::currentIndexChanged,&dlg,show);
        show();dlg.exec();
    });
}
