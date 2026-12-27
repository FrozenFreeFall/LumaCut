#include "LiveBridge.h"
#include "Editor.h"
#include "Preview.h"
#include "EditOps.h"
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QDockWidget>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimer>
#include <QVBoxLayout>

using Obj=QJsonObject;
namespace {
const int maxRequest=4*1024*1024, maxReply=24*1024*1024;
QString endpoint(const QString &channel) {return "LumaCut-ai-"+channel;}
QByteArray wire(const Obj &o) {return QJsonDocument(o).toJson(QJsonDocument::Compact)+'\n';}
Obj failure(QString code,QString message) {return {{"error",code},{"message",message}};}
const QStringList safeEdits={
    "clip.add","clip.concat","clip.split","clip.trim","clip.speed","clip.delete","clip.copy",
    "clip.reorder","clip.move","clip.reverse","clip.replace","clip.freeze","clip.detach",
    "clip.group","clip.ungroup","clip.link","clip.unlink","clip.compound","clip.unpack",
    "clip.update","clip.transform","clip.audio","clip.transition","clip.copyAttributes",
    "clip.color","clip.effect","clip.slip","clip.slide","clip.roll","clip.jl",
    "timeline.ripple","timeline.range","timeline.marker","timeline.erase","timeline.split",
    "timeline.close-gaps","keyframe.set","keyframe.remove","keyframe.clear","track.add",
    "subtitle.add","subtitle.update","subtitle.style","subtitle.replace","subtitle.split",
    "subtitle.merge","subtitle.highlight","subtitle.dictionary","color.grade","title.add","shape.add","adjustment.add","audio.crossfade",
    "edit.byTranscript","edit.applyPlan","edit.removeFillers","multicam.cut"
};

void simulate(cli::Context &c,const QJsonArray &edits,const cli::Registry &reg) {
    if(edits.isEmpty() || edits.size()>200) cli::fail("INVALID_TASK","请提供 1 到 200 条时间线操作");
    c.cancelled=[] {return false;};
    c.progress=[](int,QString){};
    for(int i=0;i<edits.size();++i) {
        const auto edit=edits.at(i).toObject();
        const auto key=edit["action"].toString();
        try {
            if(!safeEdits.contains(key) || edit.contains("lut")) cli::fail("FORBIDDEN","操作未在桌面开放 "+key);
            reg.validate(edit);
            reg.get(key).handler(c,edit);
        } catch(cli::Error &error) {
            error.message=QString("第 %1 项 %2 · %3").arg(i+1).arg(key,error.message);
            throw;
        }
    }
}
Obj sendToEditor(cli::Context &c,const Obj &a) {
    const auto channel=a["channel"].toString();
    if(!QRegularExpression("^[0-9a-f]{32}$").match(channel).hasMatch())
        cli::fail("INVALID_CHANNEL","请从桌面的 AI 联动面板复制本次连接码");
    auto request=a;
    request["dryRun"]=c.dry;
    const auto bytes=wire(request);
    if(bytes.size()>maxRequest) cli::fail("TOO_LARGE","桌面请求超过 4 MB");
    QLocalSocket socket;
    socket.connectToServer(endpoint(channel));
    if(!socket.waitForConnected(2000)) cli::fail("OFFLINE","连接已断开，请核对桌面连接码");
    if(socket.write(bytes)!=bytes.size()) cli::fail("OFFLINE","请求发送失败");
    while(socket.bytesToWrite()>0)
        if(!socket.waitForBytesWritten(5000)) cli::fail("TIMEOUT","请求发送失败");
    while(!socket.canReadLine()) {
        if(socket.bytesAvailable()>maxReply) cli::fail("TOO_LARGE","请分页查询");
        if(!socket.waitForReadyRead(15000) && !socket.canReadLine()) cli::fail("TIMEOUT","桌面未返回结果，请先检查当前版本再重试");
    }
    const auto reply=cli::parseObject(socket.readLine());
    if(reply.contains("error")) cli::fail(reply["error"].toString(),reply["message"].toString());
    return reply;
}
Obj rawProject(const Project &p) {
    QString error;
    auto bytes=p.serialize("diff.lcproj",error);
    if(bytes.isEmpty()) cli::fail("INVALID_PROJECT",error);
    auto o=QJsonDocument::fromJson(bytes).object();
    auto clips=o.take("clips").toArray();
    const auto times=EditOps::starts(p);
    Obj byId;
    for(int i=0;i<clips.size();++i) {
        auto item=clips.at(i).toObject();
        item["start"]=times.at(i);
        item["source"]=p.clips.at(i).media.path;
        byId.insert(p.clips.at(i).id,item);
    }
    o["clips"]=byId;
    return o;
}
}

namespace cli {
Obj projectDiff(const Project &before,const Project &after) {
    auto old=rawProject(before),now=rawProject(after);
    const auto left=old.take("clips").toObject(),right=now.take("clips").toObject();
    QJsonArray added,removed,modified,settings;
    for(auto it=left.begin();it!=left.end();++it) {
        if(!right.contains(it.key())) removed.append(it.key());
        else if(it.value()!=right.value(it.key())) {
            const auto a=it.value().toObject(),b=right.value(it.key()).toObject();
            QJsonArray fields;
            for(const auto &f:a.keys()) if(a[f]!=b[f]) fields.append(f);
            for(const auto &f:b.keys()) if(!a.contains(f)) fields.append(f);
            modified.append(Obj{{"id",it.key()},{"fields",fields}});
        }
    }
    for(const auto &key:right.keys()) if(!left.contains(key)) added.append(key);
    for(const auto &key:old.keys()) if(now.value(key)!=old.value(key)) settings.append(key);
    for(const auto &key:now.keys()) if(!old.contains(key)) settings.append(key);
    return {{"added",added},{"removed",removed},{"modified",modified},{"settings",settings},
        {"beforeMs",before.duration()},{"afterMs",after.duration()},{"deltaMs",after.duration()-before.duration()}};
}
void registerLive(Registry &r) {
    Fields channel{{"channel","string!"}};
    auto inspectFields=r.get("inspect").fields;
    inspectFields.insert(channel);
    r.add("desktop.inspect","读取已连接窗口、选择、播放头和版本，支持时间线分页。",inspectFields,sendToEditor,false);
    r.add("desktop.frame","获取桌面预览区当前显示的 PNG 截图，可能仍在加载。",channel,sendToEditor,false);
    r.add("desktop.status","查看当前桌面版本和最近一次编辑请求状态。",channel,sendToEditor,false);
    channel.insert("revision","string!");
    auto seek=channel;
    seek.insert("ms","int[0,604800000]!");
    seek.insert("id","string");
    r.add("desktop.seek","移动播放头，可同时选择片段。",seek,sendToEditor,false);
    channel.insert("edits","array!");
    r.add("desktop.apply","按版本提交一组可撤销的时间线操作，默认由用户审阅后生效。",channel,sendToEditor,false);
    r.add("edit.diff","比较 file 或 checkpoint 基线与当前工程，或在内存中试算 edits 的影响。",{{"file","string"},{"checkpoint","string"},{"edits","array"}},
        [&r](Context &c,const Obj &a) {
            if(int(a.contains("file"))+a.contains("edits")+a.contains("checkpoint")!=1)
                fail("INVALID_ARGUMENT","file、checkpoint 和 edits 三选一");
            if(a.contains("checkpoint")) {const auto control=c.control;return control(a);}
            if(a.contains("file")) {
                Project old;
                QString err;
                auto path=absolute(a["file"].toString());
                if(!old.load(c.input(path),err)) fail("INVALID_PROJECT",err);
                checkWorkspace(old);
                return projectDiff(old,c.p);
            }
            auto copy=c;
            simulate(copy,a["edits"].toArray(),r);
            return projectDiff(c.p,copy.p);
        },false);
}
}

class LiveBridge final : public QObject {
    Editor *ed;
    QLocalServer server;
    QDockWidget *dock;
    QLineEdit *code;
    QCheckBox *autoApply;
    QPlainTextEdit *details;
    QPushButton *accept,*reject;
    QLabel *status;
    QString state="idle",requestId,base;
    std::optional<Project> pending;
    cli::Registry reg;
    QString revision() const {return QString::number(ed->liveRevision);}
    bool busy() const {return ed->importing || QApplication::activeModalWidget();}
    void finish(QString result,QString text) {
        state=result;
        status->setText(text);
        pending.reset();
        accept->setEnabled(false);
        reject->setEnabled(false);
    }
    void commit() {
        if(!pending) return;
        if(base!=revision()) {finish("stale","工程已变化，请重新读取后再提交");return;}
        if(busy()) {status->setText("编辑器正在执行其他任务，请稍后再应用");return;}
        int selected=-1;
        const auto id=ed->project.clips.value(ed->selected).id;
        for(int i=0;i<pending->clips.size();++i) if(pending->clips.at(i).id==id) selected=i;
        ed->change(*pending,selected,ed->preview->position(),"应用 AI 剪辑");
        finish("applied","已应用，可按 Ctrl+Z 撤销");
    }
    Obj summary() const {
        return {{"revision",revision()},{"status",state},{"requestId",requestId},
            {"positionMs",ed->preview->position()},{"automatic",autoApply->isChecked()}};
    }
    Obj handle(Obj a) {
        if(code->text().isEmpty() || a.value("channel").toString()!=code->text()) cli::fail("OFFLINE","连接已过期");
        const bool dry=a.take("dryRun").toBool();
        const auto key=a.value("action").toString();
        if(!key.startsWith("desktop.")) cli::fail("FORBIDDEN","不支持此操作");
        reg.validate(a);
        if(pending && base!=revision()) finish("stale","工程已变化，已取消旧请求");
        auto out=summary();
        if(key=="desktop.status") return out;
        if(key=="desktop.frame") {
            QBuffer buf;
            buf.open(QIODevice::WriteOnly);
            if(!ed->preview->grab().save(&buf,"PNG")) cli::fail("FRAME_FAILED","预览截图失败");
            out["imageBase64"]=QString::fromLatin1(buf.data().toBase64());
            out["mimeType"]="image/png";
            out["loading"]=ed->preview->isRendering();
            return out;
        }
        cli::Context c;
        c.p=ed->project;
        c.file=ed->projectPath;
        c.name=QFileInfo(c.file).completeBaseName();
        cli::identifyMedia(c);
        if(key=="desktop.inspect") {
            QJsonArray ids;
            for(int i:ed->selection()) if(i>=0 && i<c.p.clips.size()) ids.append(c.p.clips.at(i).id);
            out["selection"]=ids;
            out["availableEdits"]=QJsonArray::fromStringList(safeEdits);
            out["project"]=cli::inspect(c,a);
            return out;
        }
        if(a.value("revision").toString()!=revision()) cli::fail("STALE_REVISION","工程已变化，请重新读取");
        if(busy()) cli::fail("EDITOR_BUSY","请在当前操作结束后重试");
        if(key=="desktop.seek") {
            const auto ms=a.value("ms").toInteger();
            if(ms>c.p.duration()) cli::fail("INVALID_TIME","位置超出时间线");
            const int index=a.contains("id")?cli::clipIndex(c.p,a.value("id").toString()):-1;
            if(!dry) {
                if(index>=0) ed->select(index);
                ed->seek(ms);
            }
            return summary();
        }
        if(key!="desktop.apply") cli::fail("FORBIDDEN","不支持此操作");
        if(pending && !dry) cli::fail("REVIEW_PENDING","已有操作等待审阅");
        const auto before=c.p;
        const auto edits=a.value("edits").toArray();
        simulate(c,edits,reg);
        const auto diff=cli::projectDiff(before,c.p);
        if(!dry) {
            pending=c.p;
            base=revision();
            requestId=QUuid::createUuid().toString(QUuid::Id128);
            state="pending";
            status->setText(QString("新增 %1 · 删除 %2 · 修改 %3\n%4 → %5").arg(diff["added"].toArray().size())
                .arg(diff["removed"].toArray().size()).arg(diff["modified"].toArray().size())
                .arg(timeCode(before.duration()),timeCode(c.p.duration())));
            details->setPlainText(QString::fromUtf8(QJsonDocument(edits).toJson(QJsonDocument::Indented)));
            accept->setEnabled(true);reject->setEnabled(true);
            if(autoApply->isChecked()) commit();
            else dock->raise();
        }
        out=summary();
        out["changes"]=diff;
        out["dryRun"]=dry;
        return out;
    }
    void receive(QLocalSocket *socket) {
        if(socket->property("done").toBool()) return;
        if(socket->bytesAvailable()>maxRequest) { socket->abort();return; }
        if(!socket->canReadLine()) return;
        socket->setProperty("done",true);
        Obj reply;
        try {reply=handle(cli::parseObject(socket->readLine()));}
        catch(const cli::Error &e) {reply=failure(e.code,e.message);}
        auto bytes=wire(reply);
        if(bytes.size()>maxReply) bytes=wire(failure("TOO_LARGE","响应过大，请分页查询"));
        socket->write(bytes);
        socket->disconnectFromServer();
    }
public:
    LiveBridge(Editor *editor,QMenu *menu):QObject(editor),ed(editor) {
        dock=new QDockWidget("AI 桌面联动",ed);
        dock->setObjectName("aiBridge");
        auto body=new QWidget;
        auto layout=new QVBoxLayout(body);
        auto label=new QLabel("仅本机连接。连接方可读取当前工程和画面。关闭面板将断开连接并作废连接码。");
        label->setWordWrap(true);
        layout->addWidget(label);
        code=new QLineEdit;
        code->setReadOnly(true);
        code->setObjectName("aiChannel");
        layout->addWidget(code);
        auto copy=new QPushButton("复制连接码");
        layout->addWidget(copy);
        connect(copy,&QPushButton::clicked,this,[this]{QApplication::clipboard()->setText(code->text());});
        autoApply=new QCheckBox("自动应用本次连接的编辑");
        layout->addWidget(autoApply);
        status=new QLabel;
        status->setWordWrap(true);
        layout->addWidget(status);
        details=new QPlainTextEdit;
        details->setReadOnly(true);
        details->setPlaceholderText("待审阅的编辑将在这里显示");
        layout->addWidget(details);
        accept=new QPushButton("应用这组编辑");
        accept->setObjectName("aiAccept");
        reject=new QPushButton("拒绝");
        layout->addWidget(accept);layout->addWidget(reject);
        connect(accept,&QPushButton::clicked,this,[this]{commit();});
        connect(reject,&QPushButton::clicked,this,[this]{finish("rejected","已拒绝");});
        dock->setWidget(body);
        ed->addDockWidget(Qt::RightDockWidgetArea,dock);
        dock->hide();
        auto toggle=dock->toggleViewAction();
        toggle->setObjectName("aiConnect");
        menu->addAction(toggle);
        server.setSocketOptions(QLocalServer::UserAccessOption);
        connect(dock,&QDockWidget::visibilityChanged,this,[this](bool shown){
            if(!shown) {
                server.close();code->clear();details->clear();autoApply->setChecked(false);
                finish("idle","连接已关闭");
            } else if(!server.isListening()) {
                const auto channel=QUuid::createUuid().toString(QUuid::Id128);
                requestId.clear();
                if(server.listen(endpoint(channel))) {code->setText(channel);finish("idle","等待连接");}
                else finish("offline",server.errorString());
            }
        });
        connect(&server,&QLocalServer::newConnection,this,[this]{
            while(auto s=server.nextPendingConnection()) {
                s->setReadBufferSize(maxRequest+1);
                connect(s,&QLocalSocket::readyRead,this,[this,s]{receive(s);});
                connect(s,&QLocalSocket::disconnected,s,&QObject::deleteLater);
                QTimer::singleShot(15000,s,&QLocalSocket::abort);
                receive(s);
            }
        });
    }
};
void installLiveBridge(Editor *e,QMenu *m) { new LiveBridge(e,m); }
