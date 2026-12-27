#include "Editor.h"
#include "EditOps.h"
#include "MediaReader.h"
#include "Transcribe.h"
#include "SubtitleTools.h"
#include "Timeline.h"
#include "Preview.h"
#include <QApplication>
#include <QComboBox>
#include <QSlider>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <cmath>

void Editor::filterLibrary() {
    if (!library) return;
    const auto old=library->currentItem();
    auto *keep=old;
    QVector<QListWidgetItem *> items;
    const int sort=sorting->currentIndex();
    const auto text=filter->text().trimmed();
    const int kind=category->currentIndex();
    const QSignalBlocker block(library);
    while (library->count()) items.append(library->takeItem(0));
    QHash<QString,int> indices;
    for (int i=0;i<project.library.size();++i) indices.insert(project.library.at(i).path,i);
    auto index=[&](auto *item){return indices.value(item->data(Qt::UserRole).toString());};
    std::stable_sort(items.begin(),items.end(),[&](auto *a,auto *b){
        if (sort==1) return QString::localeAwareCompare(a->text(),b->text())<0;
        if (sort==2) return project.library.at(index(a)).durationMs>project.library.at(index(b)).durationMs;
        return index(a)<index(b);
    });
    int visible=0;
    QListWidgetItem *last=nullptr;
    for (auto *item : std::as_const(items)) {
        library->addItem(item);
        const Media &m=project.library.at(index(item));
        const int cat=m.kind==MediaKind::Gif?4:int(m.kind)+1;
        const auto label=QFileInfo(m.path).fileName()+" "+m.tags+" "+m.folder;
        const bool match=!kind || kind==cat || (kind==5 && m.favorite) ||
            (kind==6 && usedPaths.contains(m.path)) || (kind==7 && !usedPaths.contains(m.path));
        const bool show=match && label.contains(text,Qt::CaseInsensitive);
        item->setHidden(!show);
        if (show) { ++visible; last=item; }
        else if (item==keep) keep=nullptr;
    }
    library->setCurrentItem(keep?keep:last);
    count->setText(QString::number(visible));
    add->setEnabled(visible>0);
}

void Editor::editLibrary(int action) {
    if (action==0) return importFolder();
    auto *item=library->currentItem();
    if (!item) return notice("请先选择素材");
    int i=project.mediaIndex(item->data(Qt::UserRole).toString());
    if (i<0) return;
    if (action==2) {
        auto next=project;
        for (auto *entry : library->selectedItems()) {
            const auto path=entry->data(Qt::UserRole).toString();
            for (const auto &clip : std::as_const(project.clips))
                if (clip.media.path==path) return notice("素材正在时间线上使用，请先移除相应片段");
            const int idx=next.mediaIndex(path);
            if (idx>=0) next.library.removeAt(idx);
        }
        change(next,selected,preview->position(),"已从素材库中移除，保留源文件");
        return;
    }
    preview->pause();
    const auto m=project.library.at(i);
    QDialog dialog(this);
    dialog.setWindowTitle(QFileInfo(m.path).fileName());
    dialog.resize(720,460);
    auto *layout=new QVBoxLayout(&dialog);
    auto *player=new Preview(&dialog);
    auto *bar=new QSlider(Qt::Horizontal);
    bar->setRange(0,int(m.durationMs));
    auto *toggle=new QPushButton("播放 / 暂停");
    auto *time=new QLabel(timeCode(0)+" / "+timeCode(m.durationMs));
    layout->addWidget(player,1);
    layout->addWidget(bar);
    layout->addWidget(time);
    layout->addWidget(toggle);
    connect(toggle,&QPushButton::clicked,player,&Preview::togglePlayback);
    connect(bar,&QSlider::sliderMoved,player,&Preview::seek);
    connect(player,&Preview::positionChanged,&dialog,[&](qint64 pos){
        if (!bar->isSliderDown()) bar->setValue(int(pos));
        time->setText(timeCode(pos)+" / "+timeCode(m.durationMs));
    });
    Project p;
    p.width=960; p.height=540;
    Clip c; c.media=m;c.outMs=m.durationMs;
    if (m.kind==MediaKind::Audio) c.track=5;
    p.library={m};p.clips={c};
    auto *bounds=new QHBoxLayout;
    auto mark=[&](const QString &name,const QString &key,qint64 initial) {
        auto *button=new QPushButton(name+" ("+key+")");
        auto *box=new QDoubleSpinBox;
        box->setDecimals(3);
        box->setRange(0,m.durationMs/1000.);
        box->setSingleStep(1./qMax(1,project.fps));
        box->setSuffix(" 秒");
        box->setValue(initial/1000.);
        box->setObjectName("source"+key);
        bounds->addWidget(button);
        bounds->addWidget(box);
        button->setShortcut(QKeySequence(key));
        connect(button,&QPushButton::clicked,&dialog,[box,player]{
            box->setValue(player->position()/1000.);
        });
        connect(box,&QDoubleSpinBox::editingFinished,&dialog,[box,player]{
            player->seek(qRound64(box->value()*1000));
        });
        return box;
    };
    auto *begin=mark("入点","I",0);
    auto *end=mark("出点","O",m.durationMs);
    layout->addLayout(bounds);
    auto *options=new QHBoxLayout;
    auto *lanes=new QComboBox;
    for (int n=0;n<project.tracks.size();++n) {
        const int kind=project.trackKind(n);
        if (project.tracks[n].locked || kind==1 || (kind==2 && !m.hasAudio) ||
            (kind==0 && m.kind==MediaKind::Audio)) continue;
        lanes->addItem(project.tracks.at(n).name,n);
    }
    const int target=lanes->findData(m.kind==MediaKind::Audio?7:0);
    if (target>=0) lanes->setCurrentIndex(target);
    lanes->setObjectName("sourceTrack");
    auto *mode=new QComboBox;
    mode->addItems({"插入播放头","覆盖播放头区间","替换所选片段（保留效果）","追加到轨道末尾"});
    mode->setObjectName("sourceMode");
    auto *apply=new QPushButton("使用选段");
    apply->setObjectName("sourceApply");
    options->addWidget(lanes,1);
    options->addWidget(mode,2);
    options->addWidget(apply);
    layout->addLayout(options);
    auto *hint=new QLabel;
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto update=[&]{
        const auto length=qRound64((end->value()-begin->value())*1000);
        const bool replacement=mode->currentIndex()==2;
        const bool ok=length>=project.minimumSourceMs(c) &&
            (replacement ? editable(selected) && !project.clips.at(selected).isText() : lanes->count()>0);
        lanes->setEnabled(!replacement);
        apply->setEnabled(ok);
        hint->setText(ok ? QString("选段时长 %1   ·   工程播放头 %2").arg(timeCode(length),timeCode(preview->position()))
                         : "检查原片入出点、目标轨道或待替换片段，选段至少保留一帧。");
    };
    for (auto *spin:{begin,end}) connect(spin,&QDoubleSpinBox::valueChanged,&dialog,update);
    connect(mode,&QComboBox::currentIndexChanged,&dialog,update);
    connect(apply,&QPushButton::clicked,&dialog,[&]{
        player->pause();
        if (placeRange(m,lanes->currentData().toInt(),qRound64(begin->value()*1000),
                       qRound64(end->value()*1000),mode->currentIndex())) dialog.accept();
        else hint->setText("目标轨道不支持该素材，或原片时长不足以替换当前片段。");
    });
    update();
    player->setProject(p,0);
    dialog.exec();
}

void Editor::importSubtitles(const QString &file) {
    if (project.tracks[3].locked) return notice("字幕轨道已锁定");
    const auto path=file.isEmpty()?QFileDialog::getOpenFileName(this,"导入 UTF-8 字幕",{},"字幕 (*.srt *.vtt *.ass *.ssa *.lrc *.txt)"):file;
    if (path.isEmpty()) return;
    QVector<Clip> cues;
    QString error;
    if (!readSubtitles(path,cues,error)) return void(QMessageBox::warning(this,"字幕导入失败",error));
    auto next=project;
    next.clips+=cues;
    change(next,int(project.clips.size()),cues.first().startMs,QString("已导入 %1 条字幕").arg(cues.size()));
}
void Editor::exportSubtitles() {
    QStringList labels; QVector<int> ids;
    for(int i=3;i<project.tracks.size();++i) if(project.trackKind(i)==1) {
        const auto &lane=project.tracks.at(i);
        labels<<QString("T%1 · %2%3").arg(ids.size()+1).arg(lane.name,lane.hidden?"（已隐藏）":"");
        ids<<i;
    }
    labels<<"全部可见文字（包含标题与标注）"; ids<<-1;
    bool ok=false;
    const auto label=QInputDialog::getItem(this,"导出字幕","选择文字轨",labels,0,false,&ok);
    if(!ok) return;
    QString filter;
    QString path=QFileDialog::getSaveFileName(this,"导出 UTF-8 字幕","字幕",
        "SubRip (*.srt);;WebVTT (*.vtt);;ASS (*.ass);;LRC (*.lrc);;纯文本 (*.txt)",&filter);
    if(path.isEmpty()) return;
    auto suffix=QFileInfo(path).suffix().toLower();
    if(!QStringList{"srt","ass","vtt","lrc","txt"}.contains(suffix)) {
        path+="."+filter.section("*.",1,1).section(')',0,0);
        if(QFileInfo::exists(path) && QMessageBox::question(this,"确认覆盖",path)!=QMessageBox::Yes) return;
    }
    QString error;
    if(!writeSubtitles(path,project,error,ids.at(labels.indexOf(label)))) QMessageBox::warning(this,"字幕导出失败",error);
    else notice("字幕已写入 "+path);
}
void Editor::addText(int track,const QString &initial) {
    if (project.tracks[track].locked) return notice("文字轨已锁定");
    bool ok=false;
    const auto text=QInputDialog::getMultiLineText(this,track==3?"添加字幕":"标题与标注",
        "从播放头开始，可拖动两侧调整时长",initial,&ok).trimmed();
    if (!ok || text.isEmpty()) return;
    if (text.size()>16384) return notice("文字过长，请拆分");
    Clip c;
    c.media={"",604800000,0,0,false,MediaKind::Text};
    c.startMs=preview->position();
    c.track=track;
    c.caption=text;
    c.outMs=3000;
    if (track==3) c.y=.34;
    else {c.fontSize=84;c.outline=3;c.textBackground="#00000000";c.shadow=true;}
    auto next=project;
    next.clips.append(c);
    change(next,int(next.clips.size()-1),c.startMs,"已添加文字，可在画面上拖动或调整文字样式");
}
void Editor::separateAudio() {
    if (!editable(selected) || !project.clips.at(selected).media.hasAudio ||
        project.clips.at(selected).isAudio() || project.clips.at(selected).freeze)
        return notice("请选中带原声的视频片段");
    if (project.tracks.at(5).locked) return notice("请先解锁 A1");
    auto p=project;
    auto &clip=p.clips[selected];
    Clip a;
    a.media=clip.media;
    for (auto key:{"audioStream","bass","middle","treble","compressor","limiter","voiceFx","pitch","pan"})
        if (clip.fx.contains(key)) a.fx[key]=clip.fx.value(key);
    if (clip.linkId.isEmpty()) clip.linkId=EditOps::newId();
    a.linkId=clip.linkId;
    a.compoundId=clip.compoundId;
    a.inMs=clip.inMs;a.outMs=clip.outMs;a.track=5;
    a.startMs=p.startOf(selected);a.speed=clip.speed;a.volume=clip.volume;
    a.reverse=clip.reverse;a.keys=clip.keys;
    a.fadeInMs=clip.fadeInMs;a.fadeOutMs=clip.fadeOutMs;
    a.duck=clip.duck;a.normalize=clip.normalize;a.denoise=clip.denoise;
    clip.volume=0;
    for (auto &k : clip.keys) k.volume=0;
    p.clips.append(a);
    change(p,int(p.clips.size()-1),a.startMs,"原声已分离并关联，可通过剪辑菜单解除关联");
}
void Editor::freezeFrame() {
    if (!editable(selected) || project.clips.at(selected).track || project.clips.at(selected).isImage() ||
        project.clips.at(selected).freeze)
        return notice("请先选中主轨视频并定位到需要定格的帧");
    const auto t=preview->position();
    auto p=project;
    Clip c=p.clips.at(selected);
    const auto dt=t-p.startOf(selected);
    if (dt<0 || dt>=c.duration()) return notice("播放头需要在所选视频内");
    const auto source=c.reverse?c.outMs-1-qRound64(dt*c.speed):c.inMs+qRound64(dt*c.speed);
    const auto state=c.at(dt);
    c.x=state.x;c.y=state.y;c.scale=state.scale;c.opacity=state.opacity;c.rotation=state.rotation;
    c.inMs=qBound(c.inMs,source,c.outMs-1);
    c.outMs=qMin<qint64>(604800000,c.inMs+2000);
    if (c.outMs-c.inMs<100) return notice("定格帧超出可用时间范围");
    c.keys.clear();c.reverse=false;c.speed=1;c.volume=0;c.freeze=true;c.transition.clear();
    int insertAt=selected;
    if (dt>0) {
        if (!p.split(t,selected)) return notice("靠近切点，请移动播放头后重试");
        ++insertAt;
    }
    c.id=EditOps::newId();
    c.linkId.clear();
    p.clips.insert(insertAt,c);
    if (p.ripple) {
        auto lanes=EditOps::followers(p);
        lanes.insert(0);
        EditOps::insertTime(p,t,c.duration(),lanes);
        insertAt=EditOps::findClip(p,c.id);
    }
    change(p,insertAt,t,"已插入两秒定格");
}

void Editor::speedCurve() {
    if (importing) return notice("请等待素材导入完成");
    if (!editable(selected)) return notice("请先选择可编辑片段");
    const auto &old=project.clips.at(selected);
    if (old.isText() || old.freeze || old.isImage() || old.outMs-old.inMs<300)
        return notice("选择至少 0.3 秒的音视频片段");
    QDialog d(this);
    d.setWindowTitle("曲线变速");
    auto *form=new QFormLayout(&d);
    auto *mode=new QComboBox;
    mode->addItems({"自定义","慢 → 快","快 → 慢","中间加速","中间慢放"});
    form->addRow("预设",mode);
    QVector<QDoubleSpinBox*> values;
    for (auto label : {"起始速度","中间速度","结束速度"}) {
        auto *s=new QDoubleSpinBox;
        s->setRange(.25,4);s->setValue(old.speed);s->setSingleStep(.25);s->setSuffix(" ×");
        form->addRow(label,s);
        values.append(s);
    }
    connect(mode,&QComboBox::currentIndexChanged,&d,[&](int i){
        if (!i) return;
        const double presets[][3]={{.5,1,2},{2,1,.5},{1,3,1},{1,.4,1}};
        for (int j=0;j<3;++j) values[j]->setValue(presets[i-1][j]);
    });
    const qint64 length=old.outMs-old.inMs;
    int count=qMin(24,int(length/100));
    form->addRow(new QLabel(QString("平滑插值为 %1 个可编辑片段，可一次撤销").arg(count)));
    auto *ok=new QPushButton("应用到片段");
    connect(ok,&QPushButton::clicked,&d,&QDialog::accept);
    form->addRow(ok);
    if (!d.exec()) return;
    auto next=project;
    next.clips.removeAt(selected);
    qint64 time=project.startOf(selected);
    for (int i=0;i<count;++i) {
        auto tmp=project;
        const int j=old.reverse?count-1-i:i;
        if (!tmp.trim(selected,old.inMs+length*j/count,old.inMs+length*(j+1)/count))
            return notice("片段太短，无法生成变速曲线");
        auto c=tmp.clips.at(selected);
        const double f=2.*i/(count-1);
        const int part=f<1?0:1;
        const double blend=.5-.5*std::cos((f-part)*3.14159265359);
        c.setSpeed(qBound(.25,values[part]->value()*(1-blend)+values[part+1]->value()*blend,4.));
        if (i) {c.id=EditOps::newId();c.transition.clear();c.fadeInMs=0;}
        if (i+1<count) c.fadeOutMs=0;
        if (c.track) c.startMs=time;
        next.clips.insert(selected+i,c);
        time+=c.duration();
    }
    EditOps::remapSpeedCurve(project,next,selected);
    change(next,selected,project.startOf(selected),"已应用分段曲线变速");
}

void Editor::newProxy(int divisor) {
    preview->setProject(project,preview->position(),divisor);
    if (divisor==1) return notice("预览使用原始素材");
    requestProxy(divisor);
}
void Editor::requestProxy(int divisor) {
    QVector<Media> files;
    for (const auto &m : std::as_const(project.library)) {
        const auto key=QString::number(divisor)+m.path;
        if (m.kind==MediaKind::Video && !proxyJobs.contains(key) && proxyPath(m,divisor).isEmpty()) {
            files.append(m);
            proxyJobs.insert(key);
        }
    }
    if (files.isEmpty()) return;
    auto *job=new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[this,job,divisor,files,id=generation]{
        if (id==generation) for (const auto &m : files) proxyJobs.remove(QString::number(divisor)+m.path);
        if (id==generation && quality->currentData().toInt()==divisor) {
            if (!preview->isPlaying()) preview->setProject(project,preview->position(),divisor);
            notice(job->result().isEmpty()?"代理已就绪，导出使用原始素材":"部分代理生成失败，使用原始素材："+job->result());
        }
        job->deleteLater();
    });
    notice("正在后台生成低分辨率代理…");
    job->setFuture(QtConcurrent::run(&cachePool,[files,divisor,flag=stopped]{
        QString errors;
        for (const auto &m : files) {
            if (flag->load()) break;
            QString err;
            if (createProxy(m,divisor,err,[flag]{return flag->load();}).isEmpty()) errors=err;
        }
        return errors;
    }));
}

void Editor::updateClipTransform(double dx,double dy,double factor,double angle) {
    if (!editable(selected) || project.clips.at(selected).isAudio())
        return notice("请先选中未锁定的画面或文字片段");
    const qint64 t=preview->position()-project.startOf(selected);
    auto p=project;
    auto &c=p.clips[selected];
    if (t<0 || t>=c.duration()) return notice("播放头没有位于所选片段内");
    auto update=[&](auto &k){
        k.x=qBound(-5.,k.x+dx,5.);
        k.y=qBound(-5.,k.y+dy,5.);
        k.scale=qBound(.01,k.scale*factor,10.);
        k.rotation=qBound(-3600.,k.rotation+angle,3600.);
    };
    if (c.keys.isEmpty()) update(c);
    else {
        auto key=c.at(t);
        auto it=std::lower_bound(c.keys.begin(),c.keys.end(),t,[](auto k,qint64 ms){return k.ms<ms;});
        update(key);
        if (it!=c.keys.end() && it->ms==t) *it=key;
        else if (c.keys.size()<512) c.keys.insert(it,key);
        else return notice("关键帧达到上限");
    }
    change(p,selected,preview->position(),"已更新画面位置与变换");
}
void Editor::recognize() {
    if (importing || project.tracks[3].locked) return notice("请先完成导入并解锁字幕轨");
    preview->pause();
    QVector<Clip> cues;
    TranscribeRegion region;
    if (!transcribeAudio(this,project,cues,&region,selected) || cues.isEmpty()) return;
    auto p=project;
    const int first=replaceTranscription(p,cues,region);
    if(first<0) return notice("已有字幕受到保护，没有写入重复字幕");
    change(p,first,p.startOf(first),QString("已写入 %1 条识别字幕，可撤销").arg(p.clips.size()-first));
}

void Editor::bilingual() {
    if (project.tracks[3].locked || importing) return notice("请先完成导入并解锁字幕轨");
    const auto path=QFileDialog::getOpenFileName(this,"选择同时间轴译文，追加到已有字幕下方",{},"SubRip (*.srt)");
    if (path.isEmpty()) return;
    QString error;
    QVector<Clip> translations;
    if (!readSrt(path,translations,error)) return void(QMessageBox::warning(this,"无法读取译文",error));
    auto next=project;
    int matched=0,first=-1;
    for (int i=0;i<next.clips.size();++i) {
        auto &c=next.clips[i];
        if (c.track!=3 || !c.isText() || (c.fx.value("adjustment").toBool() || c.fx.contains("shape"))) continue;
        QStringList extra;
        for (const auto &t : std::as_const(translations)) {
            const auto overlap=qMin(c.startMs+c.duration(),t.startMs+t.duration())-qMax(c.startMs,t.startMs);
            if (overlap*2>=qMin(c.duration(),t.duration()) && !c.caption.contains(t.caption)) extra<<t.caption;
        }
        if (extra.isEmpty()) continue;
        const auto text=c.caption+"\n"+extra.join(" ");
        if (text.size()>16384) continue;
        c.caption=text;
        c.fx.remove("asr"); c.fx.remove("glyphMs");
        if (first<0) first=i;
        ++matched;
    }
    if (!matched) return notice("未匹配到时间重叠的译文，请先把原字幕导入 T1");
    change(next,first,next.startOf(first),QString("已合并 %1 条双语字幕，可撤销").arg(matched));
}
