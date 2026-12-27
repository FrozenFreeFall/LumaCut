#include "Mcp.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>
#include <iostream>
#include <optional>

namespace cli {
namespace {
using Obj=QJsonObject;
using Array=QJsonArray;
const QStringList versions{"2025-11-25","2025-06-18","2025-03-26","2024-11-05"};
const QSet<QString> queries{"capabilities","version","schema","inspect","project.check","history",
    "media.info","media.duplicates","media.transcript","media.analyze","media.scenes","media.blurDetect",
    "media.silence","media.beats","edit.diff","desktop.inspect","desktop.status","desktop.frame","subtitle.proofread","sequence.list","media.ocr","media.search",
    "media.privacy","media.chapters","media.highlights","audio.measure","voice.list"};
// Only commands with reviewed file inputs are exposed. Batch template files
// and queue controllers can themselves describe jobs and stay CLI-only.
bool exposed(const QString &name) {
    static const QSet<QString> allowed{
        "project.create","project.open","project.update","project.saveAs","project.backup",
        "media.import","media.update","media.remove","media.relink","media.contactSheet","media.keyframes",
        "edit.byScenes","edit.applyPlan","edit.byTranscript","edit.byBeats","edit.syncAudio","edit.reframe",
        "edit.removeFillers","edit.removeSilence","audio.crossfade","title.add","adjustment.add","shape.add",
        "keyframe.set","keyframe.remove","keyframe.clear","subtitle.recognize","subtitle.add","subtitle.update",
        "subtitle.import","subtitle.export","subtitle.replace","subtitle.split","subtitle.merge","subtitle.bilingual",
        "subtitle.style","snapshot","cover","preview","export","quality.check","undo","redo","rollback",
        "sequence.create","sequence.switch","sequence.insert","sequence.rename","multicam.cut",
        "checkpoint","desktop.apply","desktop.seek","subtitle.highlight","subtitle.dictionary","subtitle.translate","subtitle.speakers","color.grade","color.scopes","exchange.export",
        "voice.speak","voice.dub","audio.process","audio.separate"
    };
    return queries.contains(name)||allowed.contains(name)||name.startsWith("clip.")||
           name.startsWith("track.")||name.startsWith("timeline.");
}
QString toolName(QString key) {
    return "lumacut_"+key.replace('.','_').replace('-','_');
}

struct Server {
    const Registry &reg;
    QString session,channel;
    bool dry=false,readOnly=false,started=false,ready=false;
    QSet<QString> enabled;
    QMap<QString,QString> mapping;
    Array tools;

    Server(const Registry &r,QStringList args,QString name,bool preview):reg(r),dry(preview) {
        session="mcp-"+(name=="default"?QUuid::createUuid().toString(QUuid::WithoutBraces):name);
        QString dir=".";
        QSet<QString> allow;
        while (!args.isEmpty()) {
            const auto k=args.takeFirst();
            if (k=="--read-only") {readOnly=true;continue;}
            if (args.isEmpty() || args.first().startsWith("--")) fail("MISSING_ARGUMENT",k);
            const auto v=args.takeFirst();
            if (k=="--root") dir=v;
            else if (k=="--channel") channel=v;
            else if (k=="--allow") {
                if (v.trimmed().isEmpty()) fail("INVALID_ARGUMENT","--allow 不能为空");
                for (const auto &key:v.split(',')) { reg.get(key.trimmed());allow<<key.trimmed(); }
            } else fail("UNKNOWN_ARGUMENT",k);
        }
        const auto canonical=QFileInfo(dir).canonicalFilePath();
        if(canonical.isEmpty() || !QDir::setCurrent(canonical)) fail("INVALID_PATH","MCP 工作目录不存在");
        setWorkspaceLimit(canonical);
        for(auto it=reg.commands.cbegin();it!=reg.commands.cend();++it) {
            const auto key=it.key();
            if(!exposed(key) || !it->handler || (!allow.isEmpty()&&!allow.contains(key)) ||
               (readOnly&&!queries.contains(key)) || (key.startsWith("desktop.")&&channel.isEmpty())) continue;
            enabled<<key;
            const auto tool=toolName(key);
            mapping.insert(tool,key);
            auto schema=reg.schema(key);
            auto props=schema["properties"].toObject();
            auto required=schema["required"].toArray();
            props.remove("action");required.removeFirst();
            if(key.startsWith("desktop.")) {
                props.remove("channel");
                for (int j=0;j<required.size();++j) if (required.at(j)=="channel") {required.removeAt(j);break;}
            }
            props["dryRun"]=Obj{{"type","boolean"},{"description","仅预演操作，跳过文件发布"}};
            schema["properties"]=props;schema["required"]=required;
            schema.remove("x-mutates");
            tools.append(Obj{{"name",tool},{"description",it->description},{"inputSchema",schema},
                {"annotations",Obj{{"readOnlyHint",queries.contains(key)},{"openWorldHint",false}}}});
        }
        if(!allow.isEmpty()&&enabled!=allow) fail("UNSUPPORTED_TOOL","allow 中包含未开放或禁用的命令");
        if(!readOnly && allow.isEmpty()) {
            mapping.insert("lumacut_run","run");
            Obj fields{{"actions",Obj{{"type","array"},{"items",Obj{{"type","object"}}},
                     {"minItems",1},{"maxItems",1000}}},{"dryRun",Obj{{"type","boolean"}}}};
            tools.append(Obj{{"name","lumacut_run"},{"description","按顺序执行已开放的剪辑操作。actions 每项含点号 action。"},
                {"inputSchema",Obj{{"type","object"},{"properties",fields},{"required",Array{"actions"}},{"additionalProperties",false}}}});
        }
    }

    void check(Obj &a,bool batch) const {
        const auto key=a.value("action").toString();
        if(!enabled.contains(key) || (batch&&standalone(key))) fail("FORBIDDEN","未开放的操作 "+key);
        if(key.startsWith("desktop.")) {
            if(a.contains("channel")) fail("FORBIDDEN","连接码由服务端提供");
            a["channel"]=channel;
        }
        for(const auto &item:a.value("edits").toArray()) {
            const auto nested=item.toObject();
            if(key=="desktop.apply" && !enabled.contains(nested.value("action").toString()))
                fail("FORBIDDEN","桌面操作超出授权范围");
            for(const auto &field:QStringList{"file","output","cover","lut"})
                if(nested.contains(field)) fail("FORBIDDEN","内嵌编辑不能访问文件");
        }
        reg.validate(a);
        for (const auto &k:QStringList{"file","output","cover","lut"}) if(a.contains(k)) {
            const auto path=a.value(k).toString();
            if(k=="lut" && (path=="none"||path.isEmpty())) continue;
            workspacePath(path);
        }
    }
    Obj call(const Obj &params) {
        const auto key=mapping.value(params.value("name").toString());
        if(key.isEmpty()) fail("UNKNOWN_TOOL","找不到工具");
        if(params.contains("arguments")&&!params.value("arguments").isObject()) fail("INVALID_ARGUMENT","arguments 必须为对象");
        auto a=params.value("arguments").toObject();
        if(a.contains("dryRun") && !a.value("dryRun").isBool()) fail("INVALID_ARGUMENT","dryRun 必须为布尔值");
        const bool preview=a.take("dryRun").toBool() || dry;
        if (key=="run") {
            const auto ops=a.value("actions").toArray();
            if(a.size()!=1 || ops.isEmpty() || ops.size()>1000) fail("INVALID_ARGUMENT","需要 1 到 1000 条 actions");
            for (int i=0;i<ops.size();++i) {
                auto op=ops[i].toObject();
                try {check(op,true);} catch(Error &e) {e.action=op.value("action").toString();e.index=i;throw;}
            }
        } else {
            if(a.contains("action")) fail("INVALID_ARGUMENT","操作名由工具指定");
            a["action"]=key;
            check(a,false);
        }
        auto data=execute(reg,a,session,preview);
        Array content;
        auto image=data.take("imageBase64").toString();
        QString mime="image/png";
        if(!preview && (key=="snapshot" || key=="cover" || key=="media.contactSheet")) {
            const auto file=data.value("output").toString();
            if(!file.isEmpty() && QFileInfo(file).isFile() && QFileInfo(file).size()<=4*1024*1024) {
                workspacePath(file);
                image=QString::fromLatin1(readFile(file,4*1024*1024).toBase64());
                if(!file.endsWith(".png",Qt::CaseInsensitive)) mime="image/jpeg";
            }
        }
        Obj response{{"success",true},{"action",key},{"dryRun",preview},{"data",data}};
        auto bytes=QJsonDocument(response).toJson(QJsonDocument::Compact);
        content.append(Obj{{"type","text"},{"text",QString::fromUtf8(bytes)}});
        if(!image.isEmpty()) content.append(Obj{{"type","image"},{"data",image},{"mimeType",mime}});
        return {{"content",content},{"structuredContent",response},{"isError",false}};
    }
    std::optional<Obj> dispatch(const Obj &req) {
        const auto id=req.value("id");
        const auto method=req.value("method").toString();
        auto error=[&](int code,const QString &msg)->Obj{
            return {{"jsonrpc","2.0"},{"id",id.isDouble()||id.isString()?id:QJsonValue(QJsonValue::Null)},
                {"error",Obj{{"code",code},{"message",msg}}}};
        };
        if (req.value("jsonrpc")!="2.0"||method.isEmpty()||(!id.isUndefined()&&!id.isDouble()&&!id.isString()))
            return error(-32600,"Invalid Request");
        if (id.isUndefined()) {
            if(method=="notifications/initialized" && started) ready=true;
            return {};
        }
        if(req.contains("params")&&!req.value("params").isObject()) return error(-32602,"Invalid params");
        auto params=req.value("params").toObject();
        Obj result;
        if (method=="initialize") {
            if(started) return error(-32600,"Already initialized");
            auto version=params.value("protocolVersion").toString();
            if(version.isEmpty()) return error(-32602,"Missing protocolVersion");
            started=true;
            result={{"protocolVersion",versions.contains(version)?version:versions.first()},
                    {"serverInfo",Obj{{"name","lumacut"},{"version",LUMA_VERSION}}},
                    {"capabilities",Obj{{"tools",Obj{{"listChanged",false}}}}},
                    {"instructions","工作目录由启动参数指定。时间为整数毫秒。先 inspect 和预演，再执行编辑并用 project.saveAs 另存。"}};
        } else if (method=="ping") result={};
        else if (!ready) return error(-32002,"Server not initialized");
        else if (method=="tools/list") result={{"tools",tools}};
        else if (method=="tools/call") {
            if(!mapping.contains(params.value("name").toString())) return error(-32602,"Unknown tool");
            try { result=call(params); }
            catch(const Error &e) {
                Obj detail{{"code",e.code},{"message",e.message}};
                if(e.index>=0) detail["index"]=e.index;
                if(!e.action.isEmpty()) detail["action"]=e.action;
                Obj response{{"success",false},{"error",detail}};
                result={{"isError",true},{"structuredContent",response},{"content",Array{
                    Obj{{"type","text"},{"text",QString::fromUtf8(QJsonDocument(response).toJson(QJsonDocument::Compact))}}}}};
            }
        } else return error(-32601,"Method not found");
        return Obj{{"jsonrpc","2.0"},{"id",id},{"result",result}};
    }
};
}
int serveMcp(const Registry &registry,QStringList args,QString session,bool dry,void (*send)(const Obj &)) {
    if(args.contains("--help")) {
        send(registry.schema("mcp"));return 0;
    }
    Server server(registry,args,session,dry);
    std::string line;
    while(std::getline(std::cin,line)) {
        if(line.empty() || line=="\r") continue;
        QJsonParseError e;
        QJsonDocument doc;
        if(line.size()<=16*1024*1024) doc=QJsonDocument::fromJson(QByteArray::fromStdString(line),&e);
        if(line.size()>16*1024*1024 || e.error!=QJsonParseError::NoError) {
            send(Obj{{"jsonrpc","2.0"},{"id",QJsonValue::Null},{"error",Obj{{"code",-32700},{"message","Parse error"}}}});
            continue;
        }
        const auto reply=server.dispatch(doc.object());
        if(reply) send(*reply);
    }
    return 0;
}
}
