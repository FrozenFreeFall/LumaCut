#include "Cli.h"
#include "EditOps.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <cmath>

namespace cli {

[[noreturn]] void fail(QString code,QString message) {
    throw Error{code,message,-1,{}};
}

// Set once at MCP process startup. Ordinary CLI and desktop sessions are unaffected.
namespace { QString limitedRoot; }
void setWorkspaceLimit(const QString &root) { limitedRoot=root; }
void workspacePath(const QString &path) {
    if(limitedRoot.isEmpty()) return;
    auto reject=[] {fail("OUTSIDE_WORKSPACE","路径必须位于 MCP 工作目录内，且不能经过文件链接");};
    if (path.isEmpty() || path.contains(QChar::Null)) reject();
    QString native=QDir::fromNativeSeparators(path);
#ifdef Q_OS_WIN
    if (native.startsWith("//") || native.mid(2).contains(':') ||
        (native.contains(':') && !QDir::isAbsolutePath(native))) reject();
#endif
    const QDir root(limitedRoot);
    const auto full=QFileInfo(native).absoluteFilePath();
    auto inside=[&](const QString &s) {
        auto relative=root.relativeFilePath(s);
        return !QDir::isAbsolutePath(relative) && relative!=".." && !relative.startsWith("../");
    };
    if(!inside(full) || native.split('/').contains("..")) reject();
    auto cur=root;
    for(const auto &part:root.relativeFilePath(full).split('/',Qt::SkipEmptyParts)) {
        QFileInfo fi(cur.filePath(part));
        if(fi.isSymLink() || fi.isJunction() || (fi.exists() && !inside(fi.canonicalFilePath()))) reject();
        cur=QDir(fi.absoluteFilePath());
    }
}
void checkWorkspace(const Project &p) {
    if(limitedRoot.isEmpty()) return;
    for(const auto &sequence:p.sequences) if(sequence) checkWorkspace(*sequence);
    for(const auto &m:p.library) workspacePath(m.path);
    for(const auto &c:p.clips) if(!c.lut.isEmpty()) workspacePath(c.lut);
}

QString absolute(QString path) {
    if (path.trimmed().isEmpty() || path.contains(QChar::Null))
        fail("INVALID_PATH","路径不能为空或含空字符");
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}
QByteArray readFile(const QString &path,qint64 limit) {
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
        fail("READ_FAILED","无法读取文件 "+path);
    if (file.size()>limit) fail("TOO_LARGE","文件超过大小限制 "+path);
    const auto bytes=file.read(limit+1);
    if (file.error()!=QFileDevice::NoError || bytes.size()>limit)
        fail("READ_FAILED","文件读取失败或过大 "+path);
    return bytes;
}
QString digest(const QString &path) {
    return QCryptographicHash::hash(readFile(path),QCryptographicHash::Sha256).toHex();
}
QJsonObject parseObject(QByteArray bytes) {
    QJsonParseError err;
    const auto doc=QJsonDocument::fromJson(bytes,&err);
    if (err.error!=QJsonParseError::NoError)
        fail("INVALID_JSON",QString("JSON 字节位置 %1，%2").arg(err.offset).arg(err.errorString()));
    if (!doc.isObject()) fail("INVALID_JSON","需要 JSON 对象");
    return doc.object();
}

QString trackName(const Project &p,int index) {
    const int kind=p.trackKind(index);
    if (kind<0) fail("UNKNOWN_TRACK","轨道不存在");
    int n=1;
    for (int i=0;i<index;++i) if (p.trackKind(i)==kind) ++n;
    return QString(kind==0?"V":kind==1?"T":"A")+QString::number(n);
}
int trackIndex(const Project &p,QString alias) {
    for (int i=0;i<p.tracks.size();++i)
        if (!trackName(p,i).compare(alias,Qt::CaseInsensitive)) return i;
    fail("UNKNOWN_TRACK","找不到轨道 "+alias);
}
int clipIndex(const Project &p,QString id) {
    const auto i=EditOps::findClip(p,id);
    if (i<0) fail("UNKNOWN_CLIP","找不到片段 "+id);
    return i;
}
int mediaIndex(const Context &ctx,QString id) {
    const int i=ctx.mediaIds.indexOf(id);
    if (i<0) fail("UNKNOWN_MEDIA","找不到素材 "+id);
    return i;
}
QString newClipId(const Project &p,QString requested) {
    if (!requested.isEmpty()) {
        if (requested.size()>128 || requested.trimmed().isEmpty())
            fail("INVALID_ID","片段 ID 长度须在 1–128 之间");
        if (EditOps::findClip(p,requested)>=0) fail("DUPLICATE_ID","片段 ID 已存在 "+requested);
        return requested;
    }
    int n=int(p.clips.size())+1;
    do { requested=QString("c%1").arg(n++,3,10,QChar('0')); } while (EditOps::findClip(p,requested)>=0);
    return requested;
}

namespace {
QJsonObject fieldSchema(QString spec) {
    if (spec.endsWith('!')) spec.chop(1);
    if (spec.startsWith("enum("))
        return {{"type","string"},{"enum",QJsonArray::fromStringList(spec.mid(5,spec.size()-6).split('|'))}};
    const auto type=spec.section('[',0,0);
    if (type=="any") return {};
    QJsonObject info{{"type",type=="int"?"integer":type=="bool"?"boolean":type}};
    if (spec.contains('[')) {
        auto limits=spec.section('[',1,1).chopped(1).split(',');
        if (!limits.value(0).isEmpty()) info["minimum"]=limits.value(0).toDouble();
        if (!limits.value(1).isEmpty()) info["maximum"]=limits.value(1).toDouble();
    }
    return info;
}
void validateValue(QString key,const QString &spec,const QJsonValue &v) {
    auto info=fieldSchema(spec);
    const auto type=info["type"].toString();
    bool valid=spec.startsWith("any");
    if (type=="string") valid=v.isString() && !v.toString().contains(QChar::Null)
        && (!spec.endsWith('!') || !v.toString().trimmed().isEmpty())
        && (!info.contains("enum") || info["enum"].toArray().contains(v));
    else if (type=="integer" || type=="number") {
        const auto n=v.toDouble();
        valid=v.isDouble() && std::isfinite(n) &&
            (type!="integer" || (n==std::trunc(n) && qAbs(n)<=9007199254740991.)) &&
            (!info.contains("minimum") || n>=info["minimum"].toDouble()) &&
            (!info.contains("maximum") || n<=info["maximum"].toDouble());
    } else if (type=="boolean") valid=v.isBool();
    else if (type=="array") valid=v.isArray();
    else if (type=="object") valid=v.isObject();
    if (!valid) fail("INVALID_ARGUMENT",QString("参数 %1 需要 %2").arg(key,spec));
}
QJsonValue convert(const QString &type,const QString &value) {
    if (type.startsWith("string") || type.startsWith("enum(")) return value;
    if (type.startsWith("bool") && (value=="1" || value=="0")) return value=="1";
    const auto parsed=QJsonDocument::fromJson(("["+value+"]").toUtf8()).array();
    if (parsed.size()==1) return parsed.first();
    if (type.startsWith("any")) return value;
    fail("INVALID_ARGUMENT","参数需要合法的 JSON 值 "+value.left(120));
}
}

Registry::Registry() {
    registerProjects(*this);
    registerLibrary(*this);
    registerEditing(*this);
    registerEffects(*this);
    registerRendering(*this);
    registerPaperEdit(*this);
    registerVoiceTools(*this);
    registerAnalysis(*this);
    registerSeries(*this);
    registerLive(*this);
    registerPro(*this);registerGrading(*this);
    registerExchange(*this);
}
void Registry::add(QString name,QString description,Fields fields,Handler handler,bool mutates) {
    if (commands.contains(name)) fail("INTERNAL","命令重复注册 "+name);
    commands.insert(name,{description,fields,handler,mutates});
}
const Command &Registry::get(QString name) const {
    const auto found=commands.constFind(name);
    if (found==commands.cend()) fail("UNKNOWN_ACTION","未知命令 "+name+"，请运行 help 或 schema");
    return found.value();
}
void Registry::validate(const QJsonObject &a) const {
    const auto name=a["action"].toString();
    const auto &fields=get(name).fields;
    for (auto it=a.begin();it!=a.end();++it) {
        if (it.key()=="action") continue;
        if (!fields.contains(it.key())) fail("UNKNOWN_ARGUMENT",name+" 没有参数 "+it.key());
        validateValue(it.key(),fields.value(it.key()),it.value());
    }
    for (auto it=fields.begin();it!=fields.end();++it)
        if (it.value().endsWith('!') && !a.contains(it.key()))
            fail("MISSING_ARGUMENT",name+" 缺少参数 "+it.key());
}
QJsonObject Registry::schema(QString name) const {
    if (!name.isEmpty()) get(name);
    QJsonArray choices,transport;
    for (auto i=commands.begin();i!=commands.end();++i) {
        if (!name.isEmpty() && name!=i.key()) continue;
        QJsonArray required{"action"};
        QJsonObject props{{"action",QJsonObject{{"const",i.key()}}}};
        for (auto j=i->fields.begin();j!=i->fields.end();++j) {
            auto field=fieldSchema(j.value());
            if (j.value()=="string!") field["pattern"]="\\S";
            if (j.key()=="name" && i.key().startsWith("project.")) field["maxLength"]=256;
            if (j.key()=="ids" || j.key()=="groups" || (j.key()=="media" && i.key()=="clip.concat"))
                field["items"]=QJsonObject{{"type","string"},{"minLength",1}};
            props[j.key()]=field;
            if (j.value().endsWith('!')) required.append(j.key());
        }
        QJsonObject node{{"type","object"},{"title",i.key()},{"description",i->description},
            {"properties",props},{"required",required},{"additionalProperties",false},{"x-mutates",i->mutates}};
        if (!i->handler || standalone(i.key())) transport.append(i.key());
        auto either=[](QString a,QString b) {
            return QJsonArray{QJsonObject{{"required",QJsonArray{a}}},QJsonObject{{"required",QJsonArray{b}}}};
        };
        if (props.contains("ids") && props.contains("id") && i.key().startsWith("clip."))
            node["oneOf"]=either("id","ids");
        if (i.key().startsWith("media.") && props.contains("id") && props.contains("file") &&
            i.key()!="media.import" && i.key()!="media.relink" && i.key()!="media.search") node["oneOf"]=either("id","file");
        choices.append(node);
    }
    if (!name.isEmpty()) return choices.first().toObject();
    const auto create=schema("project.create")["properties"].toObject();
    auto cfg=create; cfg.remove("action");
    const QJsonObject noTransport{{"properties",QJsonObject{{"action",QJsonObject{{"enum",transport}}}}}};
    const QJsonObject item{{"$ref","#/$defs/action"},{"not",noTransport}};
    const QJsonObject root{{"type","object"},{"required",QJsonArray{"actions"}},{"additionalProperties",false},
        {"properties",QJsonObject{{"project",QJsonObject{{"oneOf",QJsonArray{QJsonObject{{"type","string"}},
            QJsonObject{{"type","object"},{"properties",cfg},{"additionalProperties",false}}}}}},
        {"actions",QJsonObject{{"type","array"},{"minItems",1},{"maxItems",10000},
            {"items",item}}}}}};
    return {{"$schema","https://json-schema.org/draft/2020-12/schema"},{"title","LumaCut CLI"},
        {"$defs",QJsonObject{{"action",QJsonObject{{"oneOf",choices}}}}},
        {"oneOf",QJsonArray{QJsonObject{{"$ref","#/$defs/action"}},root}}};
}

QJsonObject Registry::arguments(QStringList args) const {
    if (args.isEmpty()) return {{"action","help"}};
    auto name=args.takeFirst();
    if (name=="--help" || name=="-h") name="help";
    if (name=="--version") name="version";
    if (!args.isEmpty() && !args.first().startsWith("--") && !commands.contains(name)
        && commands.contains(name+"."+args.first())) name+="."+args.takeFirst();
    if (args.contains("--help")) return {{"action","help"},{"command",name}};
    QJsonObject a{{"action",name}};
    if ((name=="help" || name=="schema") && !args.isEmpty() && !args.first().startsWith("--"))
        a["command"]=args.join('.');
    else {
        const auto &fields=get(name).fields;
        while (!args.isEmpty()) {
            auto flag=args.takeFirst();
            if (!flag.startsWith("--")) fail("INVALID_ARGUMENT","需要 --参数，收到 "+flag);
            const bool attached=flag.contains('=');
            QString key=flag.mid(2).section('=',0,0);
            if (!fields.contains(key) && key.contains('-')) {
                auto parts=key.split('-'); key=parts.takeFirst();
                for (auto s:parts) key+=s.left(1).toUpper()+s.mid(1);
            }
            if (!fields.contains(key)) fail("UNKNOWN_ARGUMENT",name+" 没有参数 "+key);
            if (a.contains(key)) fail("INVALID_ARGUMENT","参数重复 "+key);
            const auto type=fields.value(key);
            if (attached) a[key]=convert(type,flag.section('=',1));
            else if (type.startsWith("bool") && (args.isEmpty() || args.first().startsWith("--"))) a[key]=true;
            else if (args.isEmpty() || args.first().startsWith("--")) fail("MISSING_ARGUMENT","缺少参数值 "+key);
            else a[key]=convert(type,args.takeFirst());
        }
    }
    return a;
}
} // namespace cli
