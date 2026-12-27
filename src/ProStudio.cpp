#include "ProStudio.h"
#include "LiveBridge.h"
#include "Storage.h"
#include "Editor.h"
#include "Preview.h"
#include "EditOps.h"
#include <QDateTime>
#include <QDialog>
#include <QPainter>
#include <QMouseEvent>
#include <QFileInfo>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QUndoView>
#include <QVBoxLayout>

class Overview final : public QWidget {
    const Project &project;
    QImage layers;
    qint64 position=0, duration=1;
    std::function<void(qint64)> seek;
    void paintEvent(QPaintEvent *) override {
        if(layers.isNull() || layers.size()!=size()) {
            layers=QImage(size(),QImage::Format_RGB32);
            layers.fill(QColor("#15191e"));
            QPainter g(&layers);
            const auto times=EditOps::starts(project);
            duration=qMax(qint64(1),project.duration());
            const auto h=double(height())/project.tracks.size();
            for(int i=0;i<project.clips.size();++i) {
                const auto &clip=project.clips.at(i);
                QColor color(clip.isText()?"#efa971":clip.isAudio()?"#6bbde6":"#36c999");
                if(project.tracks.at(clip.track).hidden) color.setAlpha(80);
                g.fillRect(QRectF(double(times.at(i))*width()/duration,h*clip.track,
                    qMax(1.,double(clip.duration())*width()/duration-1),qMax(1.,h-1)),color);
            }
            g.setPen(QColor("#eac674"));
            for(auto m:project.markers) {int x=int(double(m)*width()/duration);g.drawLine(x,0,x,6);}
        }
        QPainter g(this);
        g.drawImage(0,0,layers);
        g.setPen(QPen(Qt::white,2));
        const int x=int(double(position)*(width()-1)/duration);
        g.drawLine(x,0,x,height());
    }
    void mousePressEvent(QMouseEvent *e) override {
        if(e->button()==Qt::LeftButton) seek(qBound(0LL,qRound64(e->position().x()*duration/qMax(1,width()-1)),duration));
    }
public:
    Overview(const Project &p,std::function<void(qint64)> move):project(p),seek(move) {
        setCursor(Qt::PointingHandCursor);
        setMinimumHeight(64);
        setToolTip("点击任意位置跳转，黄色短线表示标记");
    }
    void invalidate() {layers={};update();}
    void timeChanged(qint64 ms) {position=ms;update();}
};

class ProStudio final : public QObject {
    using Obj=QJsonObject;
    Editor *ed;
    QFileSystemWatcher changes;
    QTimer debounce;
    QDockWidget *monitor;
    QListWidget *events;
    cli::Registry reg;
    bool available() {
        if(!ed->importing) return true;
        ed->notice("请等待素材导入完成");
        return false;
    }
    void apply(const Obj &a,QString label) {
        if(!available()) return;
        try {
            cli::Context c;
            c.p=ed->project;c.file=ed->projectPath;
            cli::identifyMedia(c);
            cli::Outputs outputs(false);
            c.stage=[&](QString path){return outputs.reserve(path);};
            c.input=[&](QString path){return outputs.input(path);};
            c.planned=[&](QString path){return outputs.planned(path);};
            c.cancelled=[] {return false;};
            c.progress=[](int,QString){};
            reg.validate(a);
            const auto key=a["action"].toString();
            const auto &cmd=reg.get(key);
            const auto result=cmd.handler(c,a);
            QString error;
            if(c.p.serialize("check.lcproj",error).isEmpty()) cli::fail("INVALID_PROJECT",error);
            outputs.publish([]{});
            if(cmd.mutates) {
                int selected=-1;
                const bool reset=key.startsWith("sequence.") || key=="exchange.import";
                if(!reset && ed->selected>=0) {
                    auto id=ed->project.clips.at(ed->selected).id;
                    for(int i=0;i<c.p.clips.size();++i) if(c.p.clips.at(i).id==id) selected=i;
                }
                if(key.startsWith("sequence.")) label+=" · "+c.p.activeSequence;
                ed->change(c.p,selected,reset?0:ed->preview->position(),label);
                if(reset) ed->requestPosters();
            } else ed->notice(label);
            QStringList warnings;
            for(const auto &item:result["warnings"].toArray()) warnings.append(item.toString());
            if(!warnings.isEmpty()) QMessageBox::information(ed,label,warnings.mid(0,20).join('\n'));
        } catch(const cli::Error &error) {QMessageBox::warning(ed,label,error.message);}
    }
    void editSequence(QString op,QString label,bool duplicate=false) {
        auto &p=ed->project;
        bool ok=false;
        QString name;
        const auto title=QString("当前序列 · %1").arg(p.activeSequence);
        if(op=="create"||op=="rename") {
            name=QInputDialog::getText(ed,title,label+"的名称",QLineEdit::Normal,
                op=="rename"?p.activeSequence:QString("序列 %1").arg(p.sequences.size()+2),&ok);
        } else {
            if(p.sequences.isEmpty()) {ed->notice("请先创建另一条序列");return;}
            name=QInputDialog::getItem(ed,title,label,p.sequences.keys(),0,false,&ok);
        }
        if(!ok) return;
        Obj a{{"action","sequence."+op},{"name",name}};
        if(op=="create") a["duplicate"]=duplicate;
        if(op=="insert") a["time"]=ed->preview->position();
        apply(a,label);
    }
    void precise(QString op,QString label) {
        if(ed->selected<0) {ed->notice("请先选择一个片段");return;}
        bool ok=false;
        bool audio=op=="J"||op=="L";
        Obj a{{"id",ed->project.clips.at(ed->selected).id}};
        const auto ms=QInputDialog::getInt(ed,label,audio?"延伸原声（毫秒）":"偏移量（毫秒，负数向左）",
            audio?500:qRound(1000./ed->project.fps),audio?1:-3600000,3600000,1,&ok);
        if(!ok||!ms) return;
        if(audio) {a["action"]="clip.jl";a["duration"]=ms;a["mode"]=op;}
        else {a["action"]="clip."+op;a["deltaMs"]=ms;}
        apply(a,label);
    }
    void camera() {
        const auto &p=ed->project;
        const auto time=ed->preview->position();
        QStringList lanes;
        QMap<qint64,QString> cuts;
        cuts[0]="V1";
        const auto starts=EditOps::starts(p);
        for(int t=0;t<p.tracks.size();++t) {
            if(p.trackKind(t)!=0) continue;
            if(p.tracks.at(t).fx.value("multicam").toBool()) {
                for(const auto &item:p.tracks.at(t).fx.value("cuts").toList()) {
                    auto old=item.toMap();
                    cuts[old.value("time").toLongLong()]=old.value("track").toString();
                }
                continue;
            }
            for(int i=0;i<p.clips.size();++i) {
                if(p.clips.at(i).track==t && time>=starts.at(i) && time<starts.at(i)+p.clips.at(i).duration()) {
                    lanes.append(cli::trackName(p,t));break;
                }
            }
        }
        if(lanes.isEmpty()) {ed->notice("播放头所在位置没有视频机位");return;}
        bool ok=false;
        auto lane=QInputDialog::getItem(ed,"多机位 · "+timeCode(time),"从此处切换画面，保留 V1 原声",lanes,0,false,&ok);
        if(!ok) return;
        cuts[time]=lane;
        QJsonArray points;
        for(auto i=cuts.cbegin();i!=cuts.cend();++i) points.append(Obj{{"track",i.value()},{"time",i.key()}});
        apply({{"action","multicam.cut"},{"cuts",points}},"多机位切换");
    }
    void exchange(bool load) {
        if(!available()) return;
        const QString filters="OpenTimelineIO (*.otio);;Final Cut Pro XML (*.fcpxml);;EDL (*.edl)";
        auto path=load?QFileDialog::getOpenFileName(ed,"导入时间线",{},filters):
            QFileDialog::getSaveFileName(ed,"导出时间线到新文件",{},filters);
        if(path.isEmpty()) return;
        if(load) apply({{"action","exchange.import"},{"file",path}},"导入时间线");
        else apply({{"action","exchange.export"},{"output",path}},"已导出时间线");
    }
    void version(bool save) {
        if(!available()) return;
        if(ed->projectPath.isEmpty()) {ed->notice("请先保存工程，再创建或查看版本");return;}
        QDir folder(ed->projectPath+".versions");
        if(save) {
            bool ok=false;
            auto name=QInputDialog::getText(ed,"创建版本","版本说明",QLineEdit::Normal,ed->project.activeSequence,&ok);
            if(!ok) return;
            for(auto &ch:name) if(!ch.isLetterOrNumber() && ch!='-' && ch!='_') ch='_';
            const auto file=QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz")+"-"+name.left(40)+".lcproj";
            QString error;
            if(!folder.mkpath(".") || folder.exists(file) || !ed->project.save(folder.filePath(file),error))
                QMessageBox::warning(ed,"创建版本",error.isEmpty()?QString("无法创建独立版本文件"):error);
            else ed->notice("已保存版本 · "+file);
            return;
        }
        auto files=folder.entryList({"*.lcproj"},QDir::Files|QDir::NoSymLinks,QDir::Time);
        if(files.isEmpty()) {ed->notice("当前工程尚未创建版本");return;}
        bool ok=false;
        auto file=QInputDialog::getItem(ed,"版本对比","选择工程版本",files,0,false,&ok);
        if(!ok) return;
        Project candidate;
        QString error;
        if(!candidate.load(folder.filePath(file),error)) {QMessageBox::warning(ed,"版本对比",error);return;}
        try {
            auto diff=cli::projectDiff(ed->project,candidate);
            QStringList fields;
            for(auto f:diff["settings"].toArray()) fields<<f.toString();
            const QString desc=QString("切换到 %1 后，当前序列时长将从 %2 变为 %3。\n新增 %4 个片段，移除 %5 个，修改 %6 个。\n工程属性变更 · %7\n\n恢复后可撤销，保存工程后才写入原文件。")
                .arg(file,timeCode(ed->project.duration()),timeCode(candidate.duration()))
                .arg(diff["added"].toArray().size()).arg(diff["removed"].toArray().size()).arg(diff["modified"].toArray().size())
                .arg(fields.isEmpty()?QString("无"):fields.join("、"));
            if(QMessageBox::question(ed,"恢复此版本？",desc,QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)==QMessageBox::Yes) {
                ed->change(candidate,-1,0,"恢复版本 · "+file);ed->requestPosters();
            }
        } catch(const cli::Error &e) {QMessageBox::warning(ed,"版本对比",e.message);}
    }
    void palette() {
        QDialog dlg(ed);
        dlg.setWindowTitle("搜索命令");
        auto layout=new QVBoxLayout(&dlg);
        auto filter=new QLineEdit;
        auto list=new QListWidget;
        layout->addWidget(filter);layout->addWidget(list);
        filter->setPlaceholderText("输入名称或快捷键，按 Enter 执行");
        QVector<QPointer<QAction>> actions;
        for(auto menu:ed->findChildren<QMenu *>()) {
            for(auto a:menu->actions()) {
                if(a->menu() || a->isSeparator() || !a->isEnabled() || !a->isVisible() ||
                   a->text().isEmpty() || actions.contains(a) || a->objectName()=="commandPalette") continue;
                actions.append(a);
                QString text=a->text().remove('&');
                if(!menu->title().isEmpty()) text=menu->title()+"  /  "+text;
                if(!a->shortcut().isEmpty()) text+="    "+a->shortcut().toString();
                list->addItem(text);
            }
        }
        list->setCurrentRow(0);
        connect(filter,&QLineEdit::textChanged,&dlg,[=](QString s){
            int first=-1;
            for(int i=0;i<list->count();++i) {
                bool match=list->item(i)->text().contains(s.trimmed(),Qt::CaseInsensitive);
                list->item(i)->setHidden(!match);
                if(match && first<0) first=i;
            }
            list->setCurrentRow(first);
        });
        connect(filter,&QLineEdit::returnPressed,&dlg,&QDialog::accept);
        connect(list,&QListWidget::itemActivated,&dlg,&QDialog::accept);
        dlg.resize(480,520);
        if(dlg.exec()==QDialog::Accepted && actions.value(list->currentRow()))
            actions.at(list->currentRow())->trigger();
    }
    void refreshWatch() {
        const auto previous=changes.files();
        if(!previous.isEmpty()) changes.removePaths(previous);
        if(!monitor->isVisible()) return;
        QStringList files;
        if(!ed->projectPath.isEmpty()) files.append(ed->projectPath);
        for(const auto &m:ed->project.library) if(!m.path.isEmpty()) files.append(m.path);
        if(!files.isEmpty()) {
            const auto missing=changes.addPaths(files);
            if(!missing.isEmpty()) ed->notice(QString("%1 个文件缺失或无法监控").arg(missing.size()));
        }
    }
public:
    ProStudio(Editor *e,QMenu *m):QObject(e),ed(e) {
        m->addSeparator();
        auto find=m->addAction("搜索命令…",this,[this]{palette();});
        find->setObjectName("commandPalette");
        find->setShortcut(QKeySequence("Ctrl+Shift+P"));
        ed->addAction(find);
        auto seq=m->addMenu("工程序列");
        auto item=[this,seq](QString op,QString label,bool duplicate=false) {
            seq->addAction(label+"…",this,[=]{editSequence(op,label,duplicate);});
        };
        item("create","新建序列");item("create","复制当前序列",true);item("switch","切换序列");
        item("rename","重命名序列");item("insert","在剪辑点插入序列副本");item("remove","移除其他序列");
        auto fine=m->addMenu("精细修剪");
        auto trim=[this,fine](QString op,QString label) {
            fine->addAction(label+"…",this,[=]{precise(op,label);});
        };
        trim("slip","滑移素材");trim("roll","滚动剪辑点");trim("slide","滑动片段");trim("J","J 剪 · 声音先入");trim("L","L 剪 · 声音延续");
        m->addAction("多机位 · 在播放头切机…",this,[this]{camera();});
        m->addAction("导入 EDL / OTIO / FCPXML…",this,[this]{exchange(true);});
        m->addAction("导出 EDL / OTIO / FCPXML…",this,[this]{exchange(false);});
        m->addAction("创建工程版本…",this,[this]{version(true);});
        m->addAction("对比与恢复版本…",this,[this]{version(false);});
        auto nav=new QDockWidget("时间线总览",ed);
        nav->setObjectName("overviewPanel");
        auto map=new Overview(ed->project,[this](qint64 ms){ed->seek(ms);});
        nav->setWidget(map);
        ed->addDockWidget(Qt::BottomDockWidgetArea,nav);
        nav->hide();
        m->addAction(nav->toggleViewAction());
        connect(&ed->history,&QUndoStack::indexChanged,map,&Overview::invalidate);
        connect(ed,&QWidget::windowTitleChanged,map,&Overview::invalidate);
        QTimer::singleShot(0,this,[this,map]{
            connect(ed->preview,&Preview::positionChanged,map,&Overview::timeChanged);
        });
        auto undo=new QDockWidget("操作历史",ed);
        undo->setObjectName("historyPanel");
        undo->setWidget(new QUndoView(&ed->history));
        ed->addDockWidget(Qt::RightDockWidgetArea,undo);
        undo->hide();
        m->addAction(undo->toggleViewAction());
        monitor=new QDockWidget("文件变更监控",ed);
        monitor->setObjectName("watchPanel");
        auto body=new QWidget;
        auto layout=new QVBoxLayout(body);
        auto label=new QLabel("监控已保存的工程和当前序列的素材。变更仅提醒，外部文件不会自动覆盖当前编辑。");
        label->setWordWrap(true);
        events=new QListWidget;
        auto scan=new QPushButton("检查工程完整性");
        layout->addWidget(label);layout->addWidget(events);layout->addWidget(scan);
        connect(scan,&QPushButton::clicked,ed,&Editor::reviewProject);
        monitor->setWidget(body);
        ed->addDockWidget(Qt::RightDockWidgetArea,monitor);monitor->hide();
        m->addAction(monitor->toggleViewAction());
        debounce.setSingleShot(true);
        connect(&debounce,&QTimer::timeout,this,[this]{refreshWatch();});
        connect(monitor,&QDockWidget::visibilityChanged,this,[this]{refreshWatch();});
        connect(&ed->history,&QUndoStack::indexChanged,this,[this]{if(monitor->isVisible()) debounce.start(500);});
        connect(ed,&QWidget::windowTitleChanged,this,[this]{if(monitor->isVisible()) debounce.start(500);});
        connect(&changes,&QFileSystemWatcher::fileChanged,this,[this](const QString &path){
            auto text=QFileInfo(path).exists()?"文件已变化 · ":"文件已移走 · ";
            events->insertItem(0,text+path);
            if(events->count()>200) delete events->takeItem(200);
            ed->notice(text+path);
            debounce.start(500);
        });
    }
};
void installProStudio(Editor *e,QMenu *m) {new ProStudio(e,m);}
