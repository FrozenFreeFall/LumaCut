#include "AVTools.h"
#include "Capture.h"
#include "EditOps.h"
#include "Editor.h"
#include "MediaReader.h"
#include "Preview.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMediaPlayer>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QtEndian>
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
#include <QAudioBuffer>
#include <QAudioFormat>
#include <QAudioBufferOutput>
#include <QAudioOutput>
#endif
#include <cmath>
#include <algorithm>
#include <utility>

using AVAnalysis::Envelope;
QVector<QPair<qint64,qint64>> Envelope::pauses(double thresholdDb,qint64 minimum,qint64 padding) const {
    const double threshold=std::pow(10.,thresholdDb/20.);
    QVector<QPair<qint64,qint64>> result;
    int from=-1;
    for(int i=0;i<=rms.size();++i) {
        if(i<rms.size() && rms[i]<threshold) {
            if(from<0) from=i;
        } else if(from>=0) {
            const qint64 a=from*10+padding,b=i*10-padding;
            if((i-from)*10>=minimum && b-a>=40) result.append({a,b});
            from=-1;
        }
    }
    return result;
}
QVector<qint64> Envelope::onsets() const {
    QVector<qint64> out;
    // Compare short energy rises with the preceding 240 ms local floor.
    double mean=0;
    for(int i=0;i+2<rms.size();++i) {
        const auto peak=(rms[i]+rms[i+1]+rms[i+2])/3.;
        if(peak>qMax(.024,mean*1.65) && (out.isEmpty()||i*10-out.last()>=180)) out.append(i*10);
        mean+=(rms[i]-mean)/24.;
    }
    return out;
}
int Envelope::offset(const Envelope &other,double &confidence) const {
    // Cross-correlate the log energies in 10 ms increments. An external
    // recording whose first word is later must slide to the left.
    const int a=qMin(12000,int(rms.size())),b=qMin(12000,int(other.rms.size()));
    confidence=0;
    if(qMin(a,b)<30) return 0;
    QVector<double> x(a),y(b);
    for(int i=0;i<a;++i) x[i]=std::log(1.+rms[i]*500);
    for(int i=0;i<b;++i) y[i]=std::log(1.+other.rms[i]*500);
    const int required=qMin(a,b)/2;
    int best=0;
    auto examine=[&](int lag,int stride) {
        double sx=0,sy=0,xx=0,yy=0,xy=0;
        int count=0;
        for(int i=qMax(lag,0);i<qMin(a,b+lag);i+=stride) {
            const auto u=x[i],v=y[i-lag];
            sx+=u;sy+=v;xx+=u*u;yy+=v*v;xy+=u*v;
            ++count;
        }
        if(count*stride<required) return;
        const double denom=(xx*count-sx*sx)*(yy*count-sy*sy);
        if(denom<1e-9) return;
        const double score=(xy*count-sx*sy)/std::sqrt(denom);
        if(score>confidence) { confidence=score;best=lag; }
    };
    for(int lag=qMax(-3000,-b+required);lag<=qMin(3000,a-required);lag+=2) examine(lag,4);
    const int coarse=best;
    confidence=0;
    for(int lag=coarse-4;lag<=coarse+4;++lag) examine(lag,1);
    return best*10;
}

bool AVAnalysis::readEnvelope(const Clip &c,Envelope &result,QString &error,bool shortSample,
                             const std::function<bool(int)> &advance) {
    result.rms.clear();
    error.clear();
    if(!c.media.hasAudio||c.freeze) {
        error="请选择有声音的片段。";
        return false;
    }
    const auto length=qMin<qint64>(c.outMs-c.inMs,shortSample?qRound64(120000*c.speed):c.outMs-c.inMs);
    const auto start=c.reverse?c.outMs-length:c.inMs;
    const int stream=qBound(0,c.fx.value("audioStream").toInt(),qMax(0,c.media.audioStreams-1));
    const auto rate=qRound(8000./c.speed);
    const auto tool=toolPath("ffmpeg");
    if(tool.isEmpty()) { error="未找到 FFmpeg。";return false; }
    QProcess p;
    p.setStandardInputFile(QProcess::nullDevice());
    p.start(tool,{"-nostdin","-v","error","-protocol_whitelist","file,pipe",
        "-ss",QString::number(start/1000.,'f',6),"-t",QString::number(length/1000.,'f',6),
        "-i",c.media.path,"-map","0:a:"+QString::number(stream),"-vn","-ac","1","-ar",QString::number(rate),
        "-f","s16le","pipe:1"});
    if (!p.waitForStarted(10000)) {error=p.errorString();return false;}
    QByteArray data;
    do {
        p.waitForReadyRead(50);
        data+=p.readAllStandardOutput();
        const int bins=int(data.size()/160);
        for(int i=0;i<bins;++i) {
            double energy=0;
            for(int j=0;j<80;++j) {
                double sample=qFromLittleEndian<qint16>(data.constData()+160*i+2*j)/32768.;
                energy+=sample*sample;
            }
            result.rms.append(std::sqrt(energy/80));
        }
        data.remove(0,160*bins);
        if(advance && !advance(qMin(99,int(1000.*result.rms.size()*c.speed/length)))) {
            p.kill();p.waitForFinished();return false;
        }
    } while(p.state()!=QProcess::NotRunning||p.bytesAvailable());
    if(p.exitStatus()!=QProcess::NormalExit || p.exitCode()||result.rms.isEmpty()) {
        error=QString::fromUtf8(p.readAllStandardError().right(500));
        if(error.trimmed().isEmpty()) error="音频太短或无法读取所选音流。";
        return false;
    }
    if(c.reverse) std::reverse(result.rms.begin(),result.rms.end());
    return true;
}

namespace {
bool analyze(QWidget *parent,const Clip &c,Envelope &result,bool shortSample=false) {
    QProgressDialog progress("正在分析所选音流…","取消",0,100,parent);
    progress.setWindowModality(Qt::WindowModal);progress.setMinimumDuration(300);
    QString error;
    const bool ok=AVAnalysis::readEnvelope(c,result,error,shortSample,[&](int percent) {
        progress.setValue(percent);
        QApplication::processEvents();
        return !progress.wasCanceled();
    });
    if(!ok && !error.isEmpty()) QMessageBox::warning(parent,"音频分析失败",error);
    return ok;
}

QDialogButtonBox *controls(QDialog *dialog,QVBoxLayout *layout,const QString &accept="应用") {
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(accept);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    QObject::connect(buttons,&QDialogButtonBox::accepted,dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    layout->addWidget(buttons);
    return buttons;
}

bool silence(QWidget *parent,Project &p,int index) {
    Envelope data;
    if(!analyze(parent,p.clips.at(index),data)) return false;
    const auto base=p.startOf(index);
    QDialog dlg(parent);dlg.setWindowTitle("静音检测 · 可选择移除的区间");
    auto *box=new QVBoxLayout(&dlg);
    auto *form=new QFormLayout;box->addLayout(form);
    auto spin=[&](const QString &name,int low,int high,int initial,const QString &unit){
        auto *v=new QSpinBox;v->setRange(low,high);v->setValue(initial);v->setSuffix(unit);form->addRow(name,v);return v;
    };
    auto *threshold=spin("低于",-90,-6,-38," dBFS");
    auto *duration=spin("持续至少",60,60000,500," ms");
    auto *pad=spin("保留两端各",0,10000,100," ms");
    auto *rows=new QListWidget;box->addWidget(rows);
    auto *linked=new QCheckBox("联动所有未锁定轨道（关闭时仅剪所选轨道）");
    linked->setChecked(p.ripple);box->addWidget(linked);
    auto *info=new QLabel;box->addWidget(info);
    auto *buttons=controls(&dlg,box,"移除勾选区间");
    auto *mark=buttons->addButton("仅添加标记",QDialogButtonBox::ActionRole);
    QObject::connect(mark,&QPushButton::clicked,&dlg,[&]{dlg.done(2);});
    QVector<QPair<qint64,qint64>> ranges;
    auto refresh=[&]{
        ranges=data.pauses(threshold->value(),duration->value(),pad->value());
        rows->clear();
        for(auto v:std::as_const(ranges)) {
            auto *item=new QListWidgetItem(timeCode(v.first+base)+"    —    "+timeCode(v.second+base),rows);
            item->setCheckState(Qt::Checked);
        }
        info->setText(QString("检测到 %1 段静音。移除后本轨后续内容会前移，可一次撤销。").arg(rows->count()));
        mark->setEnabled(!ranges.isEmpty());
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!ranges.isEmpty());
    };
    for(auto *spinbox:{threshold,duration,pad}) QObject::connect(spinbox,&QSpinBox::valueChanged,&dlg,refresh);
    refresh();dlg.resize(530,520);
    const int mode=dlg.exec();
    if(mode==QDialog::Rejected) return false;
    const QSet<int> tracks=linked->isChecked()?QSet<int>{}:QSet<int>{p.clips.at(index).track};
    bool changed=false;
    for(int i=rows->count()-1;i>=0;--i) {
        if(rows->item(i)->checkState()!=Qt::Checked) continue;
        const auto begin=base+ranges[i].first,end=base+ranges[i].second;
        if(mode==2) {p.markers<<begin<<end;changed=true;}
        else changed|=EditOps::eraseRange(p,begin,end,tracks);
    }
    return changed;
}

void levels(Preview *preview,QVBoxLayout *layout) {
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
    auto *label=new QLabel("混音输出 · 左 / 右声道峰值");
    layout->addWidget(label);
    auto *left=new QProgressBar;
    auto *right=new QProgressBar;
    for(auto *bar:{left,right}) {
        bar->setRange(0,600);bar->setValue(0);bar->setFormat("−∞ dBFS");
        layout->addWidget(bar);
    }
    for(auto *player:preview->findChildren<QMediaPlayer *>()) {
        auto *sink=new QAudioBufferOutput(QAudioFormat(),player);
        player->setAudioBufferOutput(sink);
        QObject::connect(sink,&QAudioBufferOutput::audioBufferReceived,label,[=](const QAudioBuffer &buf) {
            if(!buf.isValid()||!player->audioOutput()) return;
            const auto fmt=buf.format();
            double peaks[2]{};
            const auto *samples=buf.constData<char>();
            for(int i=0;i<buf.frameCount();++i)
                for(int ch=0;ch<2;++ch) {
                    const auto *p=samples+fmt.bytesPerFrame()*i+qMin(ch,fmt.channelCount()-1)*fmt.bytesPerSample();
                    peaks[ch]=qMax(peaks[ch],qAbs(double(fmt.normalizedSampleValue(p))));
                }
            for(int ch=0;ch<2;++ch) {
                const double db=20*std::log10(qMax(1e-6,peaks[ch]));
                auto *bar=ch?right:left;
                bar->setValue(qBound(0,600+qRound(db*10),600));
                bar->setFormat((ch?"R  ":"L  ")+QString::number(db,'f',1)+" dBFS");
            }
            label->setText(qMax(peaks[0],peaks[1])>.98?"接近满幅 · 请检查峰值与限幅":"混音输出 · 左 / 右声道峰值");
        });
    }
#else
    Q_UNUSED(preview);
    layout->addWidget(new QLabel("实时电平表需要 Qt 6.8 或更高版本。"));
#endif
}

bool mixer(QWidget *parent,Project &p,qint64 pos) {
    QDialog dlg(parent);dlg.setWindowTitle("混音台 · 分轨音量与声像");
    auto *layout=new QVBoxLayout(&dlg);
    auto *row=new QHBoxLayout;
    layout->addLayout(row,1);
    auto *panel=new QWidget;
    auto *grid=new QGridLayout(panel);
    auto *scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setWidget(panel);
    scroll->setMinimumWidth(440);row->addWidget(scroll);
    auto *right=new QVBoxLayout;row->addLayout(right,1);
    auto *preview=new Preview;preview->setMinimumSize(310,185);right->addWidget(preview,1);
    levels(preview,right);
    QStringList names{"轨道","音量","声像","静音","独奏"};
    for(int i=0;i<names.size();++i) grid->addWidget(new QLabel(names[i]),0,i);
    int j=1;
    for(int i=0;i<p.tracks.size();++i) {
        if(p.trackKind(i)==1) continue;
        const auto &track=p.tracks.at(i);
        auto *name=new QLabel(QString::number(i+1)+"  "+track.name);
        name->setTextFormat(Qt::PlainText);
        auto *gain=new QSpinBox;gain->setRange(0,400);gain->setSuffix(" %");
        gain->setValue(qRound(100*track.fx.value("gain",1).toDouble()));
        auto *pan=new QSpinBox;pan->setRange(-100,100);
        pan->setValue(qRound(100*track.fx.value("pan",0).toDouble()));
        pan->setToolTip("−100 为左声道，100 为右声道");
        auto *mute=new QCheckBox;mute->setChecked(track.muted);
        auto *solo=new QCheckBox;solo->setChecked(track.fx.value("solo").toBool());
        int col=0;
        for(auto *w:QList<QWidget*>{name,gain,pan,mute,solo}) {
            w->setEnabled(!track.locked);
            grid->addWidget(w,j,col++);
        }
        ++j;
        auto update=[&p,i,gain,pan,mute,solo]{
            auto &t=p.tracks[i];
            t.muted=mute->isChecked();
            if(solo->isChecked()) t.fx.insert("solo",true);else t.fx.remove("solo");
            if(pan->value()) t.fx.insert("pan",pan->value()/100.);else t.fx.remove("pan");
            if(gain->value()!=100) t.fx.insert("gain",gain->value()/100.);else t.fx.remove("gain");
        };
        for(auto *widget:{gain,pan}) QObject::connect(widget,&QSpinBox::valueChanged,&dlg,update);
        for(auto *widget:{mute,solo}) QObject::connect(widget,&QCheckBox::toggled,&dlg,update);
    }
    grid->setRowStretch(j,1);
    auto *play=new QPushButton("从播放头试听当前混音");
    auto *stop=new QPushButton("暂停");
    right->addWidget(play);right->addWidget(stop);
    QObject::connect(play,&QPushButton::clicked,&dlg,[&]{
        preview->setProject(p,pos,4);preview->togglePlayback();
    });
    QObject::connect(stop,&QPushButton::clicked,preview,&Preview::pause);
    controls(&dlg,layout);dlg.resize(850,485);
    return dlg.exec()==QDialog::Accepted;
}
}

void installAVTools(Editor *editor,QMenu *menu) {
    auto add=[&](const QString &title,auto run) {
        menu->addAction(title,editor,[editor,run]{
            if(editor->importing || editor->exporting) return editor->notice("请先等待导入或导出任务结束");
            editor->preview->pause();
            run();
        });
    };
    add("分轨混音台与电平表…",[editor]{
        auto p=editor->project;
        auto pos=editor->preview->position();
        if(mixer(editor,p,pos)) editor->change(p,editor->selected,pos,"已应用轨道混音");
    });
    add("将全部音流分离到独立轨道",[editor]{
        const int index=editor->selected;
        if(!editor->editable(index)) return editor->notice("请先选择包含多个音流的素材片段");
        auto p=editor->project;
        const auto original=p.clips.at(index);
        const int streams=original.media.audioStreams;
        if(streams<2||original.freeze) return editor->notice("需要包含至少两路音频的录屏或音视频片段");
        if(p.tracks.size()+streams>Project::maxTracks) return editor->notice("轨道数量已达上限，请在片段声音中选择需要的音流");
        const auto pos=p.startOf(index);
        const auto link=original.linkId.isEmpty()?EditOps::newId():original.linkId;
        p.clips[index].linkId=link;
        p.clips[index].volume=0;
        for(auto &key:p.clips[index].keys) key.volume=0;
        for(int stream=0;stream<streams;++stream) {
            Clip c=original;
            c.track=p.addTrack(2,QString("音流 %1").arg(stream+1));
            if(c.track<0) return editor->notice("无法创建音轨");
            c.id=EditOps::newId();c.linkId=link;c.audioLane=true;c.startMs=pos;
            c.fx["audioStream"]=stream;c.transition.clear();c.caption.clear();
            p.clips.append(c);
        }
        editor->change(p,index,pos,QString("已分离 %1 条音流，原片段已静音").arg(streams));
    });
    add("两个音频片段交叉淡化…",[editor]{
        auto ids=editor->selection();
        auto p=editor->project;
        if(ids.size()!=2||!editor->editable(ids[0])||!editor->editable(ids[1])||
           !p.clips.at(ids[0]).isAudio()||!p.clips.at(ids[1]).isAudio())
            return editor->notice("请多选两个未锁定的独立音频片段");
        if(p.startOf(ids[0])>p.startOf(ids[1])) std::swap(ids[0],ids[1]);
        auto &first=p.clips[ids[0]];
        auto &last=p.clips[ids[1]];
        const int maxLength=int(qMin<qint64>(60000,qMin(first.duration(),last.duration())));
        bool accept=false;
        const auto length=QInputDialog::getInt(editor,"音频交叉淡化",
            "将后段的起点移到前段尾部并设置淡入淡出，仅移动后段。重叠毫秒数",
            qMin(500,maxLength),1,maxLength,10,&accept);
        if(!accept) return;
        first.fadeOutMs=last.fadeInMs=length;
        last.startMs=first.startMs+first.duration()-length;
        editor->change(p,ids[1],last.startMs,"已设置音频交叉淡化");
    });
    add("播放头录制旁白到 A2…",[editor]{
        if(editor->project.tracks.at(6).locked) return editor->notice("请解锁配音轨 A2");
        const auto pos=editor->preview->position();
        if(editor->project.loop||pos>=editor->project.duration()) return editor->notice("请关闭循环并定位到待配音的画面");
        const auto path=captureNarration(editor,editor->preview);
        if(!path.isEmpty()) editor->importFiles({path},6,pos);
    });
    add("添加调整图层…",[editor]{
        auto p=editor->project;
        if(p.tracks.at(4).locked) return editor->notice("请解锁标题轨");
        Clip adjustment;
        adjustment.media={"",604800000,0,0,false,MediaKind::Text};
        adjustment.track=4;adjustment.caption="调整图层";adjustment.fx["adjustment"]=true;
        const bool range=p.rangeOut>p.rangeIn;
        adjustment.startMs=range?p.rangeIn:editor->preview->position();
        adjustment.outMs=qBound<qint64>(1LL,range?p.rangeOut-p.rangeIn:qMax<qint64>(1,p.duration()-adjustment.startMs),604800000LL);
        if(!range && adjustment.startMs>=p.duration()) return editor->notice("请先选择要调整的时间段");
        p.clips<<adjustment;
        editor->change(p,int(p.clips.size())-1,adjustment.startMs,"已在标题轨添加调整图层，影响下方画面");
        editor->inspectClip(1);
    });
    add("让文字或贴图跟随主轨目标…",[editor]{
        auto ids=editor->selection();
        if(ids.size()!=2) return editor->notice("请多选一个主轨视频和一个与其重叠的文字或画面片段");
        auto p=editor->project;
        if(p.clips.at(ids.first()).track) std::swap(ids[0],ids[1]);
        const int src=ids[0],dst=ids[1];
        auto reference=p.clips.at(src);
        const auto &target=p.clips.at(dst);
        if(reference.track || reference.freeze || reference.reverse || reference.isImage() || !target.track ||
           !editor->editable(dst) || target.isAudio() || target.fx.value("adjustment").toBool())
            return editor->notice("请选中正常播放的主轨视频和未锁定的叠加层或文字");
        const auto start=qMax(p.startOf(src),p.startOf(dst));
        const auto end=qMin(p.startOf(src)+reference.duration(),p.startOf(dst)+target.duration());
        const auto t=qMax(start,editor->preview->position());
        if(t>=end) return editor->notice("请将播放头移到两个片段的重叠时间内");
        if(!target.keys.isEmpty()&&QMessageBox::question(editor,"跟踪关键帧",
            "跟踪会写入位置关键帧。原有关键帧可能改变路径，是否继续？")!=QMessageBox::Yes) return;
        reference.outMs=qMin(reference.outMs,reference.inMs+qRound64((end-p.startOf(src))*reference.speed));
        if(!editRegion(editor,reference,t-p.startOf(src),true)) return;
        if(!AVAnalysis::applyTrack(p,src,dst,reference.fx.value("tracking").toList()))
            return editor->notice("有效跟踪点不足，或关键帧数量超过 512，请缩短范围");
        editor->change(p,dst,t,"已写入目标位置关键帧，请检查跟踪效果");
    });
    menu->addSeparator();
    add("静音检测与移除停顿…",[editor] {
        if(!editor->editable(editor->selected)) return editor->notice("请先选中未锁定的音视频片段");
        auto p=editor->project;
        if(!silence(editor,p,editor->selected)) return;
        std::sort(p.markers.begin(),p.markers.end());
        p.markers.erase(std::unique(p.markers.begin(),p.markers.end()),p.markers.end());
        editor->change(p,qMin(editor->selected,int(p.clips.size())-1),qMin(editor->preview->position(),p.duration()),"已处理静音区间");
    });
    add("检测节拍并添加时间标记",[editor]{
        if(!editor->editable(editor->selected)) return editor->notice("请先选中音视频片段");
        auto p=editor->project;
        Envelope data;
        const int i=editor->selected;
        if(!analyze(editor,p.clips.at(i),data)) return;
        const auto beats=data.onsets();
        if(beats.isEmpty()) return editor->notice("没有检测到明显的节拍起点");
        if(QMessageBox::question(editor,"节拍标记",QString("检测到 %1 个能量突增点。添加到时间标尺吗？").arg(beats.size()))!=QMessageBox::Yes) return;
        const auto start=p.startOf(i);
        for(auto ms:beats) p.markers<<start+ms;
        std::sort(p.markers.begin(),p.markers.end());
        p.markers.erase(std::unique(p.markers.begin(),p.markers.end()),p.markers.end());
        editor->change(p,i,editor->preview->position(),"已添加节拍标记");
    });
    add("按波形对齐两个片段…",[editor]{
        auto ids=editor->selection();
        if(ids.size()!=2) return editor->notice("请多选带原声的视频和待对齐的录音");
        auto p=editor->project;
        if(!p.clips[ids[1]].track || (p.clips[ids[0]].isAudio()&&!p.clips[ids[1]].isAudio())) std::swap(ids[0],ids[1]);
        const int ref=ids[0],target=ids[1];
        if(!editor->editable(target)||!p.clips.at(target).track) return editor->notice("请解锁要移动的非主轨片段");
        Envelope a,b;
        if(!analyze(editor,p.clips.at(ref),a,true)||!analyze(editor,p.clips.at(target),b,true)) return;
        double confidence=0;
        const auto start=p.startOf(ref)+a.offset(b,confidence);
        if(confidence<.4) return editor->notice("两段音频匹配度不足，已保留原始位置");
        if(start<0) return editor->notice("对齐后录音将早于工程起点，请为参考片段留出片头时间");
        if(QMessageBox::question(editor,"波形对齐",QString("按前 120 秒声音匹配（偏移范围 ±30 秒）。相关度 %1，移动 %2 到 %3？")
            .arg(confidence,0,'f',2).arg(p.tracks.at(p.clips.at(target).track).name,timeCode(start)))!=QMessageBox::Yes) return;
        p.clips[target].startMs=start;
        editor->change(p,target,start,"已完成音画对齐");
    });
}
