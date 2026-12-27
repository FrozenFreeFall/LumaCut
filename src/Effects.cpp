#include "Editor.h"
#include "AVTools.h"
#include "EditOps.h"
#include "Preview.h"
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace {
// The horizontal handles are fixed at one and two thirds of the segment.
// This keeps time linear and gives preview and FFmpeg the same cubic curve.
class EaseGraph final: public QWidget {
public:
    EaseGraph(QComboBox *mode,QDoubleSpinBox *a,QDoubleSpinBox *b)
        : mode(mode),a(a),b(b) {
        setMinimumSize(170,110);
        setToolTip("拖动控制点切换至贝塞尔曲线。横轴为时间，纵轴为变化量。");
        connect(mode,&QComboBox::currentIndexChanged,this,[this]{update();});
        for(auto *control:{a,b}) connect(control,&QDoubleSpinBox::valueChanged,this,[this]{update();});
    }
protected:
    QPointF pos(double t,double value) const {
        return {10+(width()-20)*t, height()*(.8-.6*value)};
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.fillRect(rect(),QColor("#11151b"));
        p.setPen(QPen(QColor("#36414e"),1,Qt::DotLine));
        for(int i=0;i<=4;++i) {
            p.drawLine(pos(0,i/4.),pos(1,i/4.));
            p.drawLine(pos(i/4.,0),pos(i/4.,1));
        }
        const auto kind=mode->currentData().toString();
        const bool cubic=kind=="cubic";
        const QPointF left=pos(1./3,cubic?a->value():1./3),right=pos(2./3,cubic?b->value():2./3);
        p.setPen(QPen(QColor("#7896b5"),1.5));
        p.drawLine(pos(0,0),left);p.drawLine(pos(1,1),right);
        p.setBrush(QColor("#7896b5"));
        p.drawEllipse(left,4,4);p.drawEllipse(right,4,4);
        Clip clip;clip.x=0;
        Keyframe last;last.x=1;last.ms=100;
        last.easing=cubic?QString("cubic:%1:%2").arg(a->value()).arg(b->value()):kind;
        clip.keys.append(last);
        QPainterPath curve;curve.moveTo(pos(0,0));
        for(int i=1;i<=100;++i) curve.lineTo(pos(i/100.,clip.at(i).x));
        p.setPen(QPen(QColor("#58e4c9"),2));
        p.drawPath(curve);
    }
    void mousePressEvent(QMouseEvent *event) override {
        selected=event->position().x()<width()/2?a:b;
        mode->setCurrentIndex(mode->findData("cubic"));
        mouseMoveEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if(selected&&(event->buttons()&Qt::LeftButton))
            selected->setValue((.8-event->position().y()/height())/.6);
    }
private:
    QComboBox *mode;
    QDoubleSpinBox *a,*b,*selected=nullptr;
};
QFormLayout *page(QTabWidget *tabs,const QString &title) {
    auto *scroll=new QScrollArea;
    auto *panel=new QWidget;
    panel->setStyleSheet("QWidget#content {background:#1a1d24;}");
    panel->setObjectName("content");
    auto *form=new QFormLayout(panel);
    form->setContentsMargins(18,15,18,15);
    form->setVerticalSpacing(10);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    scroll->setWidgetResizable(true);
    scroll->setWidget(panel);
    tabs->addTab(scroll,title);
    return form;
}
QDoubleSpinBox *number(QFormLayout *form,const QString &text,double initial,double lo,double hi,
                       double step=1,int digits=0,const QString &suffix={}) {
    auto *box=new QDoubleSpinBox;
    box->setRange(lo,hi);box->setDecimals(digits);box->setSingleStep(step);
    box->setValue(initial);
    box->setSuffix(suffix);
    box->setKeyboardTracking(false);
    form->addRow(text,box);
    return box;
}
QCheckBox *check(QFormLayout *form,const QString &text,bool initial) {
    auto *box=new QCheckBox(text);
    box->setChecked(initial);
    form->addRow(box);
    return box;
}
QComboBox *choice(QFormLayout *form,const QString &text,const QString &value,QStringList options) {
    auto *box=new QComboBox;
    for (const auto &opt : options) box->addItem(opt.section('|',0,0),opt.section('|',1,1));
    box->setCurrentIndex(qMax(0,box->findData(value)));
    form->addRow(text,box);
    return box;
}
QPushButton *color(QFormLayout *form,const QString &text,QString initial,bool alpha=false) {
    auto *b=new QPushButton;
    auto set=[b,alpha](const QColor &v){
        b->setText(v.name(alpha?QColor::HexArgb:QColor::HexRgb));
        b->setStyleSheet("border-left: 22px solid "+v.name()+";");
    };
    set(QColor(initial));
    QObject::connect(b,&QPushButton::clicked,b,[b,set,alpha]{
        auto c=QColorDialog::getColor(QColor(b->text()),b,"选择颜色",
                alpha?QColorDialog::ShowAlphaChannel:QColorDialog::ColorDialogOptions());
        if (c.isValid()) set(c);
    });
    form->addRow(text,b);
    return b;
}
void copyStyle(const Clip &c,Clip &out) {
    out.font=c.font;out.fontSize=c.fontSize;out.textColor=c.textColor;out.textBackground=c.textBackground;
    out.outline=c.outline;out.outlineColor=c.outlineColor;out.shadow=c.shadow;out.highlight=c.highlight;out.animation=c.animation;
}
}

void Editor::inspectClip(int pageIndex) {
    if (!editable(selected)) return notice("请先选择未锁定的片段");
    if (importing) return notice("请等待导入结束");
    preview->pause();
    Project next=project;
    auto &c=next.clips[selected];
    const auto startMs=next.startOf(selected);
    const qint64 local=qBound<qint64>(0,preview->position()-startMs,c.duration()-1);
    QDialog dialog(this);
    dialog.setWindowTitle("片段编辑  ·  "+next.tracks.at(c.track).name);
    dialog.resize(940,630);
    auto *layout=new QVBoxLayout(&dialog);
    auto *body=new QHBoxLayout;
    layout->addLayout(body,1);
    auto *left=new QVBoxLayout;
    body->addLayout(left,5);
    auto *monitor=new Preview;
    monitor->setToolTip("在右侧调整参数，点击刷新预览查看效果");
    monitor->setMinimumSize(320,200);
    left->addWidget(monitor,1);
    auto *stamp=new QLabel;
    left->addWidget(stamp);
    auto *time=new QDoubleSpinBox;
    time->setDecimals(3);
    time->setRange(0,(c.duration()-1)/1000.);
    time->setPrefix("片段内定位   ");
    time->setSuffix(" 秒");
    time->setValue(local/1000.);
    time->setSingleStep(1./next.fps);
    time->setKeyboardTracking(false);
    left->addWidget(time);
    auto *keyList=new QListWidget;
    keyList->setMaximumHeight(102);
    auto *controls=new QHBoxLayout;
    auto *renderNow=new QPushButton("刷新预览");
    auto *playNow=new QPushButton("播放 / 暂停");
    auto *put=new QPushButton("写入关键帧");
    auto *drop=new QPushButton("删除帧");
    for (auto *button : {renderNow,playNow,put,drop}) controls->addWidget(button);
    left->addLayout(controls);
    left->addWidget(keyList);
    auto *tabs=new QTabWidget;
    tabs->setMinimumWidth(368);
    body->addWidget(tabs,4);
    auto *geometry=page(tabs,"画面");
    auto *fx=page(tabs,"效果");
    auto *type=page(tabs,"文字");
    auto *audio=page(tabs,"声音");
    const QString percent=" %";
    auto *x=number(geometry,"水平位置",c.x*100,-500,500,1,2,percent);
    auto *y=number(geometry,"垂直位置",c.y*100,-500,500,1,2,percent);
    auto *scale=number(geometry,"缩放",c.scale*100,1,1000,5,2,percent);
    auto *rotation=number(geometry,"旋转",c.rotation,-3600,3600,5,2," °");
    const bool adjustment=c.fx.value("adjustment").toBool();
    auto *opacity=number(adjustment?fx:geometry,adjustment?"调整图层强度":"不透明度",c.opacity*100,0,100,5,2,percent);
    auto *motion=choice(geometry,"运动预设","",{"保留关键帧|","推近|in","拉远|out","向右平移|pan","淡入淡出|fade","清除关键帧|clear"});
    auto *easeForm=c.isAudio()?audio:geometry;
    auto *ease=choice(easeForm,"进入关键帧的曲线","",{"线性|","缓入|in","缓出|out","平滑|inout","弹性|bounce","保持|hold","自定义三次贝塞尔|cubic"});
    auto *control1=number(easeForm,"控制点 1 高度",0,-1,2,.05,2);
    auto *control2=number(easeForm,"控制点 2 高度",1,-1,2,.05,2);
    easeForm->addRow(new EaseGraph(ease,control1,control2));
    control1->setEnabled(false);control2->setEnabled(false);
    connect(ease,&QComboBox::currentIndexChanged,&dialog,[&]{
        const auto custom=ease->currentData()=="cubic";
        control1->setEnabled(custom);control2->setEnabled(custom);
    });
    auto *cropLeft=number(geometry,"裁掉左侧",c.cropLeft*100,0,98,1,1,percent);
    auto *cropRight=number(geometry,"裁掉右侧",c.cropRight*100,0,98,1,1,percent);
    auto *cropTop=number(geometry,"裁掉顶部",c.cropTop*100,0,98,1,1,percent);
    auto *cropBottom=number(geometry,"裁掉底部",c.cropBottom*100,0,98,1,1,percent);
    auto *flipH=check(geometry,"水平镜像",c.flipH);
    auto *flipV=check(geometry,"垂直镜像",c.flipV);
    auto *reverse=check(c.isAudio()?audio:geometry,"倒放（含原声）",c.reverse);
    reverse->setEnabled(!c.isText() && !c.isImage() && !c.freeze);
    auto *transition=choice(fx,"入场转场",c.transition,{"无|","淡入|fade","交叉溶解|dissolve","向左滑动|slideleft",
        "推近|zoomin","闪白|fadewhite","闪黑|fadeblack"});
    if(!c.track && startMs>0) {
        transition->addItem("动态交叉溶解（含声音）","cross");
        if(c.transition=="cross") transition->setCurrentIndex(transition->count()-1);
        transition->setToolTip("动态转场使用前一段片尾以外的原始画面与声音。没有余量时，应用前会确认是否缩短前一段。");
    }
    auto *transitionMs=number(fx,"转场时长",c.transitionMs,0,60000,100,0," ms");
    auto *preset=choice(fx,"滤镜","",{"自定义|","原始|plain","暖阳|warm","冷调|cool","黑白|mono","电影|film"});
    auto *brightness=number(fx,"亮度",c.brightness,-1,1,.05,2);
    auto *contrast=number(fx,"对比度",c.contrast,0,4,.05,2);
    auto *saturation=number(fx,"饱和度",c.saturation,0,4,.05,2);
    auto *temperature=number(fx,"色温",c.temperature,-1,1,.05,2);
    auto *hue=number(fx,"色相",c.hue,-360,360,5,1," °");
    auto *exposure=number(fx,"曝光",c.exposure,-3,3,.1,2," EV");
    auto *blur=number(fx,"模糊",c.blur,0,100,1,1);
    auto *sharpen=number(fx,"锐化",c.sharpen,0,5,.1,2);
    auto *vignette=number(fx,"暗角",c.vignette,0,1,.05,2);
    auto *mosaic=number(fx,"马赛克",c.mosaic,0,200,2);
    connect(preset,&QComboBox::activated,&dialog,[&](int i){
        if (!i) return;
        brightness->setValue(i==2?.04:0);
        contrast->setValue(i==5?1.24:1);
        saturation->setValue(i==4?0:i==5?.78:1);
        temperature->setValue(i==2?.2:i==3?-.2:0);
        hue->setValue(0);exposure->setValue(0);vignette->setValue(i==5?.3:0);
    });
    auto *lut=new QLineEdit(c.lut);
    lut->setClearButtonEnabled(true);
    auto *pick=new QPushButton("导入 LUT");
    fx->addRow(pick,lut);
    connect(pick,&QPushButton::clicked,&dialog,[&]{
        const auto path=QFileDialog::getOpenFileName(&dialog,"选择 3D LUT",{},"Cube (*.cube)");
        if (!path.isEmpty()) lut->setText(path);
    });
    auto *strength=number(fx,"LUT 强度",100*c.lutStrength,0,100,5,1,percent);
    auto *mask=choice(fx,"蒙版",c.mask,{"关闭|","圆形|circle","矩形|rect","线性|linear","自绘多边形|polygon"});
    auto *region=new QPushButton("框选马赛克 · 绘制蒙版 · 运动跟踪…");
    fx->addRow(region);
    region->setEnabled(!c.isText() && !c.isAudio());
    auto *regionOn=check(fx,"局部马赛克 / 自定义蒙版范围",c.fx.value("region").toBool());
    auto *invert=check(fx,"反转蒙版与局部打码范围",c.fx.value("maskInvert").toBool());
    auto *blend=choice(fx,"混合模式",c.fx.value("blend").toString(),{"正常|","正片叠底|multiply","滤色|screen","叠加|overlay","柔光|softlight","相加|addition","差值|difference"});
    auto *stabilize=check(fx,"画面防抖（镜像填边）",c.fx.value("stabilize").toBool());
    auto *optical=check(fx,"光流补帧（慢动作，渲染较慢）",c.fx.value("optical").toBool());
    for(auto *w:{optical,stabilize}) w->setEnabled(!c.freeze&&!c.isImage()&&!c.isText());
    auto *feather=number(fx,"羽化",c.feather,0,1,.05,2);
    auto *keying=check(fx,"色度抠像",!c.chroma.isEmpty());
    auto *chroma=color(fx,"去除颜色",c.chroma.isEmpty()?"#00ff00":c.chroma);
    auto *similarity=number(fx,"相似度",c.similarity,.01,1,.01,2);
    auto *captionEdit=new QPlainTextEdit(c.caption);
    captionEdit->setMinimumHeight(76);
    type->addRow(c.isText()?"多行文字":"片段字幕",captionEdit);
    auto *font=new QFontComboBox;
    font->setCurrentFont(QFont(c.font));
    type->addRow("字体",font);
    auto *fontSize=number(type,"字号",c.fontSize,0,500,2);
    fontSize->setSpecialValueText("自动");
    auto *textColor=color(type,"文字颜色",c.textColor);
    auto *outline=number(type,"描边宽度",c.outline,0,40);
    auto *outlineColor=color(type,"描边颜色",c.outlineColor);
    auto *background=color(type,"背景与透明度",c.textBackground,true);
    auto *shadow=check(type,"投影",c.shadow);
    auto *animation=choice(type,"进出动画",c.animation,{"无|","淡入淡出|fade","滑入滑出|slide","缩放|zoom","打字机|typewriter","弹跳|bounce","滚动|scroll"});
    animation->setEnabled(c.isText());
    auto *highlight=check(type,c.fx.contains("glyphMs")?"按识别时间逐字高亮":"按字幕时长逐字高亮",c.highlight);
    highlight->setEnabled(c.isText() && animation->currentData()!="typewriter");
    connect(animation,&QComboBox::currentIndexChanged,&dialog,[&]{
        highlight->setEnabled(c.isText() && animation->currentData()!="typewriter");
    });
    auto *batch=check(type,"样式应用到同轨所有文字（保留内容与位置）",false);
    auto *gain=number(audio,"音量",100*c.volume,0,400,5,2,percent);
    auto *stream=new QComboBox;
    for(int i=0;i<qBound(1,c.media.audioStreams,256);++i) stream->addItem(QString("音流 %1").arg(i+1));
    stream->setCurrentIndex(qBound(0,c.fx.value("audioStream").toInt(),stream->count()-1));
    stream->setEnabled(stream->count()>1);
    audio->addRow("音频来源",stream);
    auto *pan=number(audio,"声像  左 − / 右 +",100*c.fx.value("pan").toDouble(),-100,100,5,0,percent);
    auto *bass=number(audio,"低频 · 120 Hz",c.fx.value("bass").toDouble(),-18,18,1,1," dB");
    auto *middle=number(audio,"中频 · 1.1 kHz",c.fx.value("middle").toDouble(),-18,18,1,1," dB");
    auto *treble=number(audio,"高频 · 8 kHz",c.fx.value("treble").toDouble(),-18,18,1,1," dB");
    auto *compressor=check(audio,"人声动态压缩",c.fx.value("compressor").toBool());
    auto *limiter=check(audio,"片段限幅（−1 dB）",c.fx.value("limiter").toBool());
    auto *voice=choice(audio,"音效",c.fx.value("voiceFx").toString(),{"无|","电话|phone","回声|echo","房间混响|room","机器人颤音|robot"});
    auto *pitch=number(audio,"变声 · 音高",c.fx.value("pitch").toDouble(),-12,12,1,1," 半音");
    auto *fadeIn=number(audio,"淡入",c.fadeInMs,0,3600000,100,0," ms");
    auto *fadeOut=number(audio,"淡出",c.fadeOutMs,0,3600000,100,0," ms");
    auto *normalize=check(audio,"统一响度（−16 LUFS）",c.normalize);
    auto *denoise=check(audio,"降噪",c.denoise);
    auto *duck=check(audio,"A2 配音讲话时自动降低此轨音量",c.duck);
    duck->setEnabled(c.track!=6);
    tabs->setTabEnabled(0,!c.isAudio());
    tabs->setTabEnabled(1,!c.isAudio());
    tabs->setTabEnabled(2,!c.isAudio());
    tabs->setTabEnabled(3,c.media.hasAudio && !c.freeze);
    if(adjustment) {
        tabs->setTabEnabled(0,false);tabs->setTabEnabled(2,false);
        for(QWidget *w:QList<QWidget*>{mask,regionOn,invert,blend,transition,transitionMs,feather,keying,chroma,similarity}) w->setEnabled(false);
        put->setEnabled(false);
    }
    tabs->setCurrentIndex(adjustment?1:c.isAudio()?3:tabs->isTabEnabled(pageIndex)?pageIndex:0);
    auto *footer=new QDialogButtonBox;
    footer->addButton("取消",QDialogButtonBox::RejectRole);
    footer->addButton("应用",QDialogButtonBox::AcceptRole);
    layout->addWidget(footer);

    qint64 cursor=local;
    auto refreshKeys=[&]{
        keyList->clear();
        stamp->setText("片段内  "+timeCode(cursor)+"    ·    点击下方关键帧可修改");
        for (auto &k : std::as_const(c.keys)) keyList->addItem(
            QString("%1    缩放 %2%    不透明度 %3%    音量 %4%")
            .arg(timeCode(k.ms)).arg(qRound(k.scale*100)).arg(qRound(k.opacity*100)).arg(qRound(k.volume*100)));
    };
    auto showState=[&](Keyframe k){
        cursor=k.ms;
        x->setValue(k.x*100);y->setValue(k.y*100);scale->setValue(k.scale*100);
        rotation->setValue(k.rotation);opacity->setValue(k.opacity*100);gain->setValue(k.volume*100);
        ease->setCurrentIndex(qMax(0,ease->findData(k.easing.section(':',0,0))));
        if(k.easing.startsWith("cubic:")) {
            control1->setValue(k.easing.section(':',1,1).toDouble());
            control2->setValue(k.easing.section(':',2,2).toDouble());
        }
        stamp->setText("片段内  "+timeCode(cursor)+"    ·    修改后点写入关键帧");
    };
    auto state=[&]{
        QString mode=ease->currentData().toString();
        if(mode=="cubic") mode+=":"+QString::number(control1->value())+":"+QString::number(control2->value());
        return Keyframe{cursor,x->value()/100,y->value()/100,scale->value()/100,
            rotation->value(),opacity->value()/100,gain->value()/100,mode};
    };
    bool modified=false;
    connect(ease,&QComboBox::currentIndexChanged,&dialog,[&]{modified=true;});
    for (auto *box : {x,y,scale,rotation,opacity,gain,control1,control2})
        connect(box,&QDoubleSpinBox::valueChanged,&dialog,[&]{modified=true;});
    auto write=[&]{
        auto it=std::lower_bound(c.keys.begin(),c.keys.end(),cursor,[](auto k,qint64 t){return k.ms<t;});
        if (it!=c.keys.end() && it->ms==cursor) *it=state();
        else if (c.keys.size()<512) c.keys.insert(it,state());
        else { QMessageBox::warning(&dialog,"无法添加","每段最多可手动添加 512 个关键帧"); return; }
        modified=false;
        refreshKeys();
    };
    auto sync=[&] {
        if (cropLeft->value()+cropRight->value()>98 || cropTop->value()+cropBottom->value()>98) {
            QMessageBox::warning(&dialog,"无法应用","请在每个方向至少保留 2% 的画面。");return false;
        }
        auto text=captionEdit->toPlainText();
        if (text.size()>(c.isText()?16384:100) || (c.isText() && text.trimmed().isEmpty())) {
            QMessageBox::warning(&dialog,"文字内容无效","片段字幕最多 100 字。独立文字不能为空，最多 16384 字。");return false;
        }
        if (!c.keys.isEmpty() && modified) { write(); if (modified) return false; }
        const auto k=state();
        if (c.keys.isEmpty()) {
            c.x=k.x;c.y=k.y;c.scale=k.scale;c.rotation=k.rotation;c.opacity=k.opacity;c.volume=k.volume;
        }
        c.cropLeft=cropLeft->value()/100;c.cropTop=cropTop->value()/100;
        c.cropRight=cropRight->value()/100;c.cropBottom=cropBottom->value()/100;
        c.flipH=flipH->isChecked();c.flipV=flipV->isChecked();c.reverse=reverse->isChecked();
        c.transition=transition->currentData().toString();c.transitionMs=int(transitionMs->value());
        c.brightness=brightness->value();c.contrast=contrast->value();c.saturation=saturation->value();
        c.temperature=temperature->value();c.hue=hue->value();c.exposure=exposure->value();
        c.blur=blur->value();c.sharpen=sharpen->value();c.vignette=vignette->value();
        c.mosaic=int(mosaic->value());c.lut=lut->text().trimmed();c.lutStrength=strength->value()/100;
        c.mask=mask->currentData().toString();c.feather=feather->value();
        c.chroma=keying->isChecked()?chroma->text():QString();c.similarity=similarity->value();
        if(c.caption!=text){c.fx.remove("asr");c.fx.remove("glyphMs");}
        c.caption=text;c.font=font->currentFont().family();c.fontSize=int(fontSize->value());
        c.textColor=textColor->text();c.outline=int(outline->value());c.outlineColor=outlineColor->text();
        c.textBackground=background->text();c.shadow=shadow->isChecked();c.highlight=highlight->isChecked();c.animation=animation->currentData().toString();
        c.fadeInMs=int(fadeIn->value());c.fadeOutMs=int(fadeOut->value());
        c.denoise=denoise->isChecked();c.normalize=normalize->isChecked();c.duck=duck->isChecked();
        auto store=[&](const QString &key,const QVariant &value){
            if(value.toString().isEmpty() || !value.toBool()) c.fx.remove(key);
            else c.fx.insert(key,value);
        };
        store("audioStream",stream->currentIndex());
        store("pan",pan->value()/100);store("bass",bass->value());
        store("middle",middle->value());store("treble",treble->value());
        store("compressor",compressor->isChecked());store("limiter",limiter->isChecked());
        store("voiceFx",voice->currentData());store("pitch",pitch->value());
        store("blend",blend->currentData());store("stabilize",stabilize->isChecked());
        store("optical",optical->isChecked());store("region",regionOn->isChecked());store("maskInvert",invert->isChecked());
        return true;
    };
    auto render=[&]{
        if (sync()) monitor->setProject(next,startMs+qMin(cursor,c.duration()-1),qMax(1,next.width/560));
    };
    connect(region,&QPushButton::clicked,&dialog,[&]{
        if(!sync()||!editRegion(&dialog,c,cursor)) return;
        mask->setCurrentIndex(qMax(0,mask->findData(c.mask)));
        regionOn->setChecked(c.fx.value("region").toBool());
        mosaic->setValue(c.mosaic);
        render();
    });
    connect(time,&QDoubleSpinBox::valueChanged,&dialog,[&](double seconds){
        if (!sync()) return;
        showState(c.at(qRound64(seconds*1000)));
        modified=false;
        render();
    });
    connect(keyList,&QListWidget::itemClicked,&dialog,[&](QListWidgetItem *item){
        showState(c.keys.at(keyList->row(item)));
        const QSignalBlocker block(time); time->setValue(cursor/1000.);
        modified=false;
        render();
    });
    connect(monitor,&Preview::positionChanged,&dialog,[&](qint64 t){
        if (monitor->isPlaying() && t>=startMs && t<startMs+c.duration()) {
            cursor=t-startMs;
            const QSignalBlocker block(time); time->setValue(cursor/1000.);
            stamp->setText("片段内  "+timeCode(cursor));
        }
    });
    connect(put,&QPushButton::clicked,&dialog,[&]{write();render();});
    connect(drop,&QPushButton::clicked,&dialog,[&]{
        const int i=keyList->currentRow();
        if (i>=0) {c.keys.removeAt(i);refreshKeys();render();}
    });
    connect(motion,&QComboBox::activated,&dialog,[&](int i){
        if (!i) return;
        c.keys.clear();
        auto a=state();a.ms=0;
        auto b=a;b.ms=qMax<qint64>(1,c.duration()-1);
        if (i==1) b.scale=qMin(10.,b.scale*1.3);
        if (i==2) a.scale=qMin(10.,a.scale*1.3);
        if (i==3) {a.x=-.12;b.x=.12;}
        if (i==4 && b.ms>3) {
            auto middle=a;middle.ms=qMin<qint64>(500,b.ms/3);
            auto tail=middle;tail.ms=b.ms-middle.ms;
            a.opacity=b.opacity=0;
            c.keys={a,middle,tail,b};
        } else if (i!=5) c.keys={a,b};
        modified=false;
        refreshKeys();
        render();
    });
    connect(monitor,&Preview::transformRequested,&dialog,[&](double dx,double dy,double zoom,double angle){
        if (c.isAudio()) return;
        x->setValue(x->value()+dx*100);
        y->setValue(y->value()+dy*100);
        rotation->setValue(rotation->value()+angle);
        scale->setValue(scale->value()*zoom);
        render();
    });
    connect(renderNow,&QPushButton::clicked,&dialog,render);
    connect(playNow,&QPushButton::clicked,monitor,&Preview::togglePlayback);
    connect(footer,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    connect(footer,&QDialogButtonBox::accepted,&dialog,[&]{
        if (!sync()) return;
        if (c.mask=="polygon" && c.fx.value("polygon").toList().size()<3) {
            QMessageBox::warning(&dialog,"请绘制蒙版","点击框选按钮，在原片画面中至少标记三个顶点。");
            return;
        }
        if(c.transition=="cross") {
            int prior=selected-1;
            while(prior>=0 && next.clips.at(prior).track) --prior;
            if(prior<0) return;
            const auto previous=next.clips.at(prior);
            const qint64 needed=qRound64(qMin<qint64>(c.transitionMs,c.duration())*previous.speed);
            const qint64 missing=needed-(previous.reverse?previous.inMs:previous.media.durationMs-previous.outMs);
            if(missing>0 && !previous.isImage() && !previous.freeze) {
                if(previous.outMs-previous.inMs-missing<next.minimumSourceMs(previous)) {
                    QMessageBox::warning(&dialog,"动态转场","前段素材太短，请缩短转场时长。");return;
                }
                if(QMessageBox::question(&dialog,"为转场预留画面",
                    QString("前段片尾没有足够的空余画面。将前一段缩短 %1 秒用于交叉播放，后续主轨片段会随之前移。继续吗？")
                    .arg(missing/previous.speed/1000.,0,'f',3),QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
                if(!next.trim(prior,previous.inMs+(previous.reverse?missing:0),previous.outMs-(previous.reverse?0:missing))) {
                    QMessageBox::warning(&dialog,"动态转场","无法缩短前一段，请检查轨道锁定和素材时长。");return;
                }
            }
        }
        dialog.accept();
    });
    refreshKeys();
    if (!c.keys.isEmpty()) showState(c.at(local));
    modified=false;
    render();
    if (!dialog.exec()) return;
    if (batch->isChecked())
        for (auto &other : next.clips)
            if (other.track==c.track && !other.caption.isEmpty() && !other.fx.value("adjustment").toBool()) copyStyle(c,other);
    const qint64 pos=next.startOf(selected)+qMin(cursor,c.duration()-1);
    if(next.startOf(selected)!=startMs) EditOps::remapFollowers(project,next);
    change(next,selected,pos,"已应用片段设置");
}
