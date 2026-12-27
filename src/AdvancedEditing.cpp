#include "Editor.h"
#include "EditOps.h"
#include "Timeline.h"
#include "Preview.h"
#include "ProjectTools.h"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace {
QString tail(const QString &path) { return path.section('/',1); }
QString nested(const QString &outer,const QString &inner) {
    return inner.isEmpty() ? outer : outer+"/"+inner;
}

void copyOptions(Clip &to,const Clip &from,std::initializer_list<const char *> keys) {
    for (auto key:keys) {
        if (from.fx.contains(key)) to.fx[key]=from.fx.value(key);
        else to.fx.remove(key);
    }
}

void copyCurve(Clip &to,const Clip &from) {
    to.keys=from.keys;
    for (auto &key:to.keys) key.ms=qRound64(key.ms*double(to.duration())/from.duration());
    to.keys.erase(std::unique(to.keys.begin(),to.keys.end(),[](const auto &a,const auto &b) {
        return a.ms==b.ms;
    }),to.keys.end());
}

void copyColor(Clip &c,const Clip &v) {
    c.brightness=v.brightness; c.contrast=v.contrast;
    c.saturation=v.saturation; c.temperature=v.temperature;
    c.hue=v.hue; c.exposure=v.exposure;
    c.lut=v.lut; c.lutStrength=v.lutStrength;
}

void copySound(Clip &c,const Clip &v) {
    c.volume=v.volume; c.fadeInMs=v.fadeInMs; c.fadeOutMs=v.fadeOutMs;
    c.duck=v.duck; c.normalize=v.normalize; c.denoise=v.denoise;
    copyOptions(c,v,{"bass","middle","treble","compressor","limiter","voiceFx","pitch","pan"});
}
}

void Editor::installEditingMenu(QMenu *menu)
{
    auto add=[this](QMenu *parent,QString label,QString name,QString key,auto fn) {
        auto *a=parent->addAction(label);
        a->setObjectName(name);
        if (!key.isEmpty()) {
            a->setShortcut(QKeySequence(key));
            a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
            addAction(a);
        }
        connect(a,&QAction::triggered,this,fn);
        return a;
    };
    auto *ripple=add(menu,"主轨跨轨波纹","ripple",{},[this]{
        auto next=project;
        next.ripple=!project.ripple;
        change(next,selected,preview->position(),next.ripple
            ? "跨轨波纹已开启。锁定轨道不参与，可在轨道右键菜单单独关闭"
            : "跨轨波纹已关闭。独立轨道保留原有时间");
    });
    ripple->setCheckable(true);
    connect(menu,&QMenu::aboutToShow,this,[this,ripple]{ripple->setChecked(project.ripple);});
    add(menu,"分割所有未锁定轨道","splitAll","Ctrl+Shift+B",[this]{splitAll();});
    add(menu,"波纹删除入点到出点","eraseRange",{},[this] {
        const auto start=project.rangeIn,end=project.rangeOut;
        if (start>=end) return notice("先在时间标尺上按 I、O 设置要删除的区间");
        auto next=project;
        QSet<int> lanes;
        for (int i=0;i<next.tracks.size();++i)
            if (!next.tracks[i].locked && (i==0 || next.tracks[i].ripple)) lanes.insert(i);
        if (lanes.isEmpty() || !EditOps::eraseRange(next,start,end,lanes)) return notice("区间内没有可修改的轨道");
        next.rangeIn=next.rangeOut=0;
        change(next,next.indexAt(start),start,"已删除选区并合拢参与波纹的轨道");
    });
    add(menu,"清除选中轨道的空隙","closeGaps",{},[this]{removeGaps();});
    auto *groups=menu->addMenu("编组、关联和复合片段");
    add(groups,"编组","group","Ctrl+Shift+G",[this]{setBundle(0,true);});
    add(groups,"解组","ungroup","Ctrl+Alt+G",[this]{setBundle(0,false);});
    add(groups,"关联片段（同步分割）","link",{},[this]{setBundle(1,true);});
    add(groups,"解除关联","unlink",{},[this]{setBundle(1,false);});
    groups->addSeparator();
    add(groups,"创建复合片段","compound",{},[this]{setBundle(2,true);});
    add(groups,"进入复合片段…","openCompound",{},[this]{editCompound();});
    add(groups,"展开复合片段","unpackCompound",{},[this]{setBundle(2,false);});
    auto *properties=menu->addMenu("原片与批量编辑");
    add(properties,"原片选段、插入、覆盖或替换…","sourceTrim",{},[this]{editLibrary(1);});
    add(properties,"复制当前片段属性","copyAttributes","Ctrl+Alt+C",[this]{
        if (selected<0) return notice("请选择要复制属性的片段");
        copiedAttributes=project.clips.at(selected);
        notice("已复制片段属性，选中目标后按 Ctrl+Alt+V");
    });
    add(properties,"选择性粘贴属性…","pasteAttributes","Ctrl+Alt+V",[this]{batchProperties(true);});
    add(properties,"批量调整速度、音量和画面…","batchProperties",{},[this]{batchProperties(false);});
}

void Editor::setBundle(int kind,bool join)
{
    const auto ids=selection();
    if (ids.isEmpty() || (join && ids.size()<2)) return notice("请按住 Ctrl 选中多个片段");
    auto next=project;
    const auto id=EditOps::newId();
    bool changed=false;
    int firstMain=-1,lastMain=-1;
    for (int i:ids) {
        if (!editable(i)) return notice("请先解锁选中的轨道");
        auto &c=next.clips[i];
        if (!c.track) {
            if (firstMain<0) firstMain=i;
            lastMain=i;
        }
        auto &field=kind==0 ? c.groupId : kind==1 ? c.linkId : c.compoundId;
        if (join && kind==2 && field.count('/')>=7) return notice("最多嵌套八层复合片段");
        changed|=join || !field.isEmpty();
        if (kind==2) field=join ? nested(id,field) : tail(field);
        else field=join ? id : QString{};
    }
    if (!changed) return notice("所选片段没有此关联");
    if (kind==2 && join && firstMain>=0) {
        for (int i=firstMain;i<=lastMain;++i)
            if (!project.clips.at(i).track && !ids.contains(i))
                return notice("复合片段中的主轨剪辑应连续");
        const auto start=project.startOf(firstMain);
        for (int i:ids) if (project.clips.at(i).track && project.clips.at(i).startMs<start)
            return notice("请让复合片段从主轨首个选中剪辑开始");
    }
    const auto text=kind==0 ? (join ? "已编组" : "已解组") :
                    kind==1 ? (join ? "已关联，移动与分割将同步" : "已解除关联") :
                              (join ? "已创建复合片段，可从剪辑菜单进入编辑" : "已展开一层复合片段");
    change(next,ids.contains(selected)?selected:ids.first(),preview->position(),text);
}

void Editor::splitAll()
{
    const auto t=preview->position();
    auto next=project;
    const auto times=EditOps::starts(project);
    QHash<QString,QString> links;
    int count=0,focus=-1;
    for (int i=int(project.clips.size())-1;i>=0;--i) {
        const auto &c=project.clips.at(i);
        if (times[i]>=t || times[i]+c.duration()<=t || !editable(i)) continue;
        if (!next.split(t,i)) return notice("有片段靠近切点不足一帧，未分割任何轨道");
        if (!c.linkId.isEmpty()) {
            if (!links.contains(c.linkId)) links.insert(c.linkId,EditOps::newId());
            next.clips[i+1].linkId=links.value(c.linkId);
        }
        ++count;
        if (focus<0 || i==selected) focus=i+1;
        else ++focus;
    }
    if (!count) return notice("播放头下没有可分割的片段");
    change(next,focus,t,QString("已同时分割 %1 个片段").arg(count));
}

void Editor::removeGaps()
{
    QSet<int> lanes;
    for (int i:selection()) {
        if (!editable(i)) return notice("请先解锁选中轨道");
        int lane=project.clips.at(i).track;
        if (lane) lanes.insert(lane);
    }
    if (lanes.isEmpty()) return notice("请选择需合拢的独立轨道上的片段，主轨会自动合拢");
    auto next=project;
    int gaps=0;
    for (int lane:lanes) {
        QVector<int> order;
        for (int i=0;i<project.clips.size();++i) if (project.clips[i].track==lane) order << i;
        std::sort(order.begin(),order.end(),[&](int a,int b){
            return project.clips[a].startMs<project.clips[b].startMs;
        });
        qint64 stop=0,shift=0;
        for (int i:order) {
            auto &c=next.clips[i];
            if (c.startMs>stop) { shift+=c.startMs-stop; ++gaps; }
            stop=qMax(stop,c.startMs+c.duration());
            c.startMs-=shift;
        }
    }
    if (!gaps) return notice("所选轨道没有空隙");
    change(next,selected,selected<0 ? 0 : next.startOf(selected),QString("已清除 %1 处空隙").arg(gaps));
}

bool Editor::placeRange(const Media &source,int track,qint64 inMs,qint64 outMs,int mode)
{
    if (inMs<0 || outMs>source.durationMs || inMs>=outMs) return false;
    auto next=project;
    const auto t=preview->position();
    if (mode==2) {
        if (!editable(selected)) return false;
        auto &c=next.clips[selected];
        if (c.isText() || (c.isAudio() && !source.hasAudio) ||
            (!c.isAudio() && source.kind==MediaKind::Audio)) return false;
        const auto duration=c.duration();
        c.media=source;
        if (c.isImage()) {
            c.freeze=c.reverse=false;
            c.speed=1;
            c.inMs=0;
            c.outMs=duration;
        } else {
            const auto needed=c.outMs-c.inMs;
            if (!c.freeze && outMs-inMs<needed) return false;
            c.inMs=inMs;
            c.outMs=inMs+needed;
        }
        if (c.outMs>604800000LL && (c.freeze || c.isImage())) return false;
        c.fx.remove("audioStream");
        change(next,selected,next.startOf(selected),"已替换素材，保留时长、调色和关键帧");
        return true;
    }
    Clip c;
    c.media=source; c.track=track; c.inMs=inMs; c.outMs=outMs;
    if (track>0 && mode==0) EditOps::insertTime(next,t,c.duration(),{track});
    const int i=EditOps::place(next,c,mode==3 ? -1 : t,mode==1);
    if (i<0) return false;
    change(next,i,next.startOf(i),mode==1 ? "已覆盖指定时段" : "已加入原片选段");
    return true;
}

void Editor::editCompound()
{
    if (selected<0 || project.clips.at(selected).compoundId.isEmpty()) return notice("请选择复合片段中的画面或声音");
    if (importing) return notice("请等待导入完成");
    const auto id=project.clips.at(selected).compoundId.section('/',0,0);
    const auto times=EditOps::starts(project);
    QSet<int> members;
    qint64 origin=project.duration(), oldLength=0;
    int anchor=-1;
    auto inside=project;
    inside.clips.clear();
    inside.markers.clear();
    inside.rangeIn=inside.rangeOut=0;
    inside.loop=false;
    for (int i=0;i<project.clips.size();++i) {
        const auto &c=project.clips.at(i);
        if (c.compoundId.section('/',0,0)!=id) continue;
        if (!editable(i)) return notice("请先解锁复合片段所用的轨道");
        if (!c.track) {
            if (anchor<0) anchor=i;
            else if (times[i]!=times[anchor]+oldLength)
                return notice("中途插入了其他主轨剪辑，请先重新编排或展开复合片段");
            oldLength+=c.duration();
        }
        members.insert(i);
        origin=qMin(origin,times[i]);
        auto child=c;
        child.compoundId=tail(c.compoundId);
        inside.clips << child;
    }
    if (anchor>=0 && times[anchor]!=origin) return notice("请先让复合片段的主轨与选区开头对齐");
    for (auto &c:inside.clips) if (c.track) c.startMs-=origin;
    preview->pause();
    QDialog dialog(this);
    dialog.setObjectName("compoundEditor");
    dialog.setWindowTitle("复合片段 · 独立剪辑");
    dialog.resize(qMax(1024,width()-64),qMax(720,height()-64));
    auto *layout=new QVBoxLayout(&dialog);
    auto *child=new Editor(&dialog);
    child->setWindowFlags(Qt::Widget);
    child->setAcceptDrops(false);
    // Editing a subsequence is transactional. It owns its own undo stack,
    // but must not save over the parent, or leave a separate recovery draft.
    disconnect(&child->history,&QUndoStack::indexChanged,child,nullptr);
    child->resetProject(inside,{});
    child->fps->setEnabled(false);
    child->canvas->setEnabled(false);
    child->name->setText("复合片段");
    for (auto *b:child->findChildren<QPushButton *>()) {
        if (b->text()=="工程" || b->text()=="保存" || b==child->render) {
            b->hide();
            if (b->menu()) for (auto *action:b->menu()->actions()) action->setEnabled(false);
        }
    }
    layout->addWidget(child,1);
    auto *bar=new QDialogButtonBox(QDialogButtonBox::Apply|QDialogButtonBox::Cancel);
    auto *apply=bar->button(QDialogButtonBox::Apply);
    apply->setText("应用到主时间线");
    apply->setObjectName("applyCompound");
    bar->button(QDialogButtonBox::Cancel)->setText("放弃子片段修改");
    auto *bottom=new QHBoxLayout;
    bottom->addWidget(new QLabel("仅应用片段和新素材。画布、轨道设置和标记沿用主工程。"),1);
    bottom->addWidget(bar);
    layout->addLayout(bottom);
    connect(bar,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    connect(apply,&QPushButton::clicked,&dialog,[&]{
        child->preview->pause();
        if (child->importing || child->project.clips.isEmpty())
            return child->notice("请等待素材导入完成，复合片段至少保留一个片段");
        if (anchor<0 && child->project.mainDuration()>0)
            return child->notice("原复合片段不占主轨，请将新增视频移至叠加轨后应用");
        for (const auto &c:std::as_const(child->project.clips)) {
            if (project.trackKind(c.track)!=child->project.trackKind(c.track) || project.tracks.at(c.track).locked)
                return child->notice("请将片段放回主工程中存在且未锁定的轨道");
        }
        dialog.accept();
    });
    if (dialog.exec()!=QDialog::Accepted) return;
    auto next=project;
    next.clips.clear();
    const auto delta=child->project.mainDuration()-oldLength;
    const auto lanes=EditOps::followers(project);
    const int at=anchor<0 ? selected : anchor;
    int focus=-1;
    for (int i=0;i<project.clips.size();++i) {
        if (i==at) {
            focus=int(next.clips.size());
            for (auto c:std::as_const(child->project.clips)) {
                if (!c.isText() && next.mediaIndex(c.media.path)<0) next.library.append(c.media);
                c.compoundId=nested(id,c.compoundId);
                if (c.track) c.startMs+=origin;
                next.clips << c;
            }
        }
        if (members.contains(i)) continue;
        auto c=project.clips.at(i);
        if (delta && lanes.contains(c.track) && c.startMs>=origin+oldLength) c.startMs+=delta;
        next.clips << c;
    }
    change(next,focus,origin,"已应用复合片段，可整体撤销");
}

void Editor::batchProperties(bool paste)
{
    const auto ids=selection();
    if (ids.isEmpty()) return notice("请先选择时间线片段");
    if (paste && !copiedAttributes) return notice("请先复制一个片段或其属性");
    for (int i:ids) if (!editable(i)) return notice("请先解锁所选轨道");
    preview->pause();
    QDialog dialog(this);
    dialog.setWindowTitle(paste ? "选择性粘贴属性" : "批量调整");
    QFormLayout form(&dialog);
    form.addRow(new QLabel(QString("将应用到 %1 个片段，跳过不适用的属性。").arg(ids.size())));
    QHash<QString,QCheckBox *> checks;
    QHash<QString,QDoubleSpinBox *> values;
    auto option=[&](QString key,QString label,bool checked=false) {
        auto *box=new QCheckBox(label);
        box->setObjectName("apply_"+key);
        box->setChecked(checked);
        checks.insert(key,box);
        form.addRow(box);
    };
    auto value=[&](QString key,QString label,double v,double lo,double hi) {
        auto *check=new QCheckBox(label);
        check->setObjectName("apply_"+key);
        auto *box=new QDoubleSpinBox;
        box->setObjectName("value_"+key);
        box->setRange(lo,hi);
        box->setValue(v);
        box->setSingleStep(hi>10 ? 5. : .1);
        box->setEnabled(false);
        connect(check,&QCheckBox::toggled,box,&QWidget::setEnabled);
        form.addRow(check,box);
        checks.insert(key,check);
        values.insert(key,box);
    };
    QComboBox *filter=nullptr;
    if (paste) {
        option("transform","位置、缩放、旋转及不透明度",true);
        option("crop","裁边和镜像",true);
        option("color","调色与 LUT",true);
        option("effects","特效、蒙版与抠像",true);
        option("transition","转场");
        option("keys","关键帧（按目标时长缩放，含音量曲线）");
        option("audio","声音、淡入淡出与降噪");
        option("speed","速度与倒放");
        option("text","文字样式和动画（保留文字）");
    } else {
        value("speed","播放速度 ×",1,.25,4);
        value("audio","音量 %",100,0,400);
        value("opacity","不透明度 %",100,0,100);
        value("scale","缩放 %",100,1,1000);
        value("brightness","亮度",0,-1,1);
        value("saturation","饱和度",1,0,4);
        value("contrast","对比度",1,0,4);
        filter=new QComboBox;
        filter->addItems({"保持原调色","还原调色","黑白","暖色","冷色","鲜艳"});
        form.addRow("调色预设",filter);
        form.addRow(new QLabel("音量、缩放与透明度将同时修改对应关键帧。"));
    }
    QDialogButtonBox buttons(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons.button(QDialogButtonBox::Ok)->setText("应用");
    form.addRow(&buttons);
    connect(&buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    connect(&buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    if (!dialog.exec()) return;
    auto enabled=[&](QString key){return checks.contains(key) && checks.value(key)->isChecked();};
    auto get=[&](QString key){return values.value(key)->value();};
    const auto source=copiedAttributes.value_or(Clip{});
    auto next=project;
    for (int i:ids) {
        auto &c=next.clips[i];
        if (enabled("speed") && !c.isText() && !c.freeze && !c.isImage()) {
            c.setSpeed(paste ? source.speed : get("speed"));
            if (paste) c.reverse=source.reverse;
        }
        if (enabled("audio") && c.media.hasAudio && !c.freeze) {
            if (paste) copySound(c,source);
            else {
                c.volume=get("audio")/100;
                for (auto &k:c.keys) k.volume=c.volume;
            }
        }
        if (enabled("keys")) copyCurve(c,source);
        if (c.isAudio()) continue;
        if (enabled("transform")) {
            c.x=source.x; c.y=source.y; c.scale=source.scale;
            c.rotation=source.rotation; c.opacity=source.opacity;
        }
        if (enabled("crop")) {
            c.cropLeft=source.cropLeft; c.cropRight=source.cropRight;
            c.cropTop=source.cropTop; c.cropBottom=source.cropBottom;
            c.flipH=source.flipH; c.flipV=source.flipV;
        }
        if (enabled("transition")) { c.transition=source.transition; c.transitionMs=source.transitionMs; }
        if (enabled("color")) copyColor(c,source);
        if (enabled("effects")) {
            c.blur=source.blur; c.sharpen=source.sharpen;
            c.vignette=source.vignette; c.mosaic=source.mosaic;
            c.mask=source.mask; c.feather=source.feather; c.chroma=source.chroma; c.similarity=source.similarity;
            copyOptions(c,source,{"blend","stabilize","optical","region","regionX","regionY","regionW","regionH",
                                  "shape","polygon","maskInvert"});
        }
        if (enabled("text") && !c.caption.isEmpty()) {
            c.font=source.font; c.fontSize=source.fontSize; c.textColor=source.textColor;
            c.outlineColor=source.outlineColor; c.outline=source.outline;
            c.shadow=source.shadow; c.highlight=source.highlight;
            c.textBackground=source.textBackground; c.animation=source.animation;
        }
        if (filter && filter->currentIndex()) {
            copyColor(c,Clip{});
            switch (filter->currentIndex()) {
            case 2: c.saturation=0; break;
            case 3: c.temperature=.25; break;
            case 4: c.temperature=-.25; break;
            case 5: c.contrast=1.12; c.saturation=1.25; break;
            }
        }
        if (enabled("opacity")) {
            c.opacity=get("opacity")/100;
            for (auto &k:c.keys) k.opacity=c.opacity;
        }
        if (enabled("scale")) {
            c.scale=get("scale")/100;
            for (auto &k:c.keys) k.scale=c.scale;
        }
        if (enabled("brightness")) c.brightness=get("brightness");
        if (enabled("saturation")) c.saturation=get("saturation");
        if (enabled("contrast")) c.contrast=get("contrast");
    }
    if (enabled("speed")) EditOps::remapFollowers(project,next);
    change(next,selected,preview->position(),paste ? "已粘贴所选属性" : "已批量修改片段属性");
    timeline->setSelections(ids);
}
