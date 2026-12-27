#include "SeriesData.h"
#include "Storage.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QSet>
#include <QThread>
#include <QUuid>
#include <algorithm>

namespace cli {
namespace {
using namespace series;
QString uid() {return QUuid::createUuid().toString(QUuid::WithoutBraces);}
QByteArray compact(const QJsonObject &o) {return QJsonDocument(o).toJson(QJsonDocument::Compact);}
QString hash(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
}
QByteArray serialize(const Project &p,const QString &path) {
    QString error;
    const auto bytes=p.serialize(path,error);
    if (bytes.isEmpty()) fail("INVALID_PROJECT",error);
    return bytes;
}
Project readProject(Context &c,const QString &path,bool preset=false) {
    if (preset ? !path.endsWith(".lcfx",Qt::CaseInsensitive)
               : !QStringList{"lcproj","lctpl"}.contains(QFileInfo(path).suffix().toLower()))
        fail("INVALID_TEMPLATE",preset?"请指定 .lcfx 预设":"请指定 .lctpl 模板或 .lcproj 工程");
    Project p;
    QString error;
    if (!p.deserialize(absolute(path),readFile(c.input(path)),error)) fail("INVALID_TEMPLATE",error);
    checkWorkspace(p);
    return p;
}
QJsonArray captions(const Project &p) {
    QJsonArray result;
    for (const auto &clip:p.clips) result.append(clip.caption);
    return result;
}
QJsonObject replaceText(Project &p,const QJsonObject &values) {
    const auto source=captions(p);
    checkVariables(variableNames(source),values);
    const auto text=fill(source,values).toArray();
    int changed=0;
    for (int i=0;i<p.clips.size();++i) {
        auto &c=p.clips[i];
        const auto value=text.at(i).toVariant().toString();
        if (value==c.caption) continue;
        if (p.tracks[c.track].locked) fail("TRACK_LOCKED","请先解锁有占位文字的轨道");
        c.caption=value;c.fx.remove("glyphMs");++changed;
    }
    return {{"changed",changed}};
}
void assignIds(Context &c) {
    c.mediaIds.clear();
    QSet<QString> used;
    for (auto &m:c.p.library) {
        if (m.id.isEmpty() || used.contains(m.id)) m.id=uid();
        used.insert(m.id); c.mediaIds.append(m.id);
    }
    for (auto &clip:c.p.clips) {
        if (clip.isText()) continue;
        const auto id=c.p.mediaIndex(clip.media.path);
        if (id>=0) clip.media.id=c.mediaIds.at(id);
    }
}
void useProject(Context &c,Project p,const QString &file,const QJsonObject &values) {
    replaceText(p,values);
    c.p=std::move(p);
    c.file.clear(); c.revision.clear();
    c.name=QFileInfo(file).completeBaseName();
    assignIds(c);
}
QJsonObject insertFragment(Context &c,const QJsonObject &args) {
    auto part=readProject(c,args["file"].toString());
    replaceText(part,args["values"].toObject());
    const bool intro=args["action"]=="template.intro";
    const auto length=part.duration();
    auto &p=c.p;
    if (!length || part.mainDuration()!=length || (!intro && p.mainDuration()!=p.duration()))
        fail("INVALID_TEMPLATE","请用主轨铺满片头片尾，追加片尾时主工程主轨也需铺满");
    const auto at=intro?0:p.duration();
    if (intro) {
        for (auto &clip:p.clips) {
            if (p.tracks[clip.track].locked) fail("TRACK_LOCKED","请先解锁会移动的片段");
            if (clip.track) clip.startMs+=length;
        }
        for (auto &m:p.markers) m+=length;
        if (p.rangeOut>p.rangeIn) {p.rangeIn+=length;p.rangeOut+=length;}
    }
    const int offset=int(p.tracks.size())-9;
    for (int i=9;i<part.tracks.size();++i)
        if (p.addTrack(part.trackKind(i),part.tracks[i].name)<0) fail("INVALID_TEMPLATE","超出轨道数量上限");
    QMap<QString,QString> ids;
    auto remap=[&](QString &id) {
        if (id.isEmpty()) return;
        if (!ids.contains(id)) ids.insert(id,uid());
        id=ids.value(id);
    };
    for (auto &clip:part.clips) {
        if (clip.track>=9) clip.track+=offset;
        if (p.tracks[clip.track].locked) fail("TRACK_LOCKED","请先解锁目标轨道");
        if (clip.track) clip.startMs+=at;
        if (!clip.isText() && p.mediaIndex(clip.media.path)<0) p.library.append(clip.media);
        clip.id=uid(); remap(clip.groupId); remap(clip.linkId); remap(clip.compoundId);
    }
    p.clips=intro?part.clips+p.clips:p.clips+part.clips;
    for (auto marker:part.markers) p.markers.append(marker+at);
    std::sort(p.markers.begin(),p.markers.end());
    p.markers.erase(std::unique(p.markers.begin(),p.markers.end()),p.markers.end());
    assignIds(c);
    return {{"start",at},{"durationMs",length},{"clips",part.clips.size()}};
}

QJsonObject applyPreset(Context &c,const QJsonObject &args) {
    const auto preset=readProject(c,args["file"].toString(),true);
    if (preset.clips.size()!=1) fail("INVALID_PRESET","效果预设须包含一个片段");
    auto clip=preset.clips.first();
    auto &target=c.p.clips[clipIndex(c.p,args["id"].toString())];
    if (c.p.tracks[target.track].locked) fail("TRACK_LOCKED","请先解锁目标轨道");
    if (target.isText()!=clip.isText() || target.isAudio()!=clip.isAudio() ||
        target.fx.value("adjustment").toBool() || clip.fx.value("adjustment").toBool())
        fail("INVALID_PRESET","效果预设与目标片段类型不匹配");
    const double factor=double(target.duration())/clip.duration();
    for (auto &key:clip.keys) key.ms=qRound64(key.ms*factor);
    clip.keys.erase(std::unique(clip.keys.begin(),clip.keys.end(),[](const auto &a,const auto &b){return a.ms==b.ms;}),clip.keys.end());
    for (const auto name:{"glyphMs","audioStream","shape"}) {
        clip.fx.remove(name);
        if (target.fx.contains(name)) clip.fx.insert(name,target.fx.value(name));
    }
    clip.id=target.id;clip.groupId=target.groupId;clip.linkId=target.linkId;clip.compoundId=target.compoundId;
    clip.media=target.media;clip.inMs=target.inMs;clip.outMs=target.outMs;clip.startMs=target.startMs;
    clip.speed=target.speed;clip.caption=target.caption;clip.freeze=target.freeze;clip.reverse=target.reverse;
    clip.track=target.track;clip.audioLane=target.audioLane;
    target=clip;
    return {{"id",target.id},{"keys",target.keys.size()}};
}

bool saveAction(const QString &action) {
    return action=="project.save" || action=="project.saveAs" || action=="project.backup";
}
void validateStep(const Registry &r,const QJsonObject &a) {
    const auto key=a["action"].toString();
    static const QSet<QString> steps{
        "project.update","project.check","inspect","media.import","media.info","media.update","media.relink",
        "title.add","shape.add","adjustment.add","snapshot","cover","preview","export","quality.check",
        "template.intro","template.outro","template.replace","preset.apply"
    };
    bool allowed=saveAction(key) || steps.contains(key);
    for (const auto &prefix:{"track.","clip.","timeline.","keyframe.","subtitle.","audio.","edit."})
        allowed|=key.startsWith(prefix);
    if (!allowed || key.contains("{{") || !r.get(key).handler)
        fail("INVALID_TEMPLATE","模板中不允许此操作 "+key);
    const auto &fields=r.get(key).fields;
    for (const auto &name:a.keys())
        if (name!="action" && !fields.contains(name)) fail("UNKNOWN_ARGUMENT",key+" 没有参数 "+name);
    for (auto i=fields.begin();i!=fields.end();++i)
        if (i.value().endsWith('!') && !a.contains(i.key())) fail("MISSING_ARGUMENT",key+" 缺少参数 "+i.key());
    if (saveAction(key) && !a.contains("file")) fail("MISSING_ARGUMENT","模板保存工程需明确指定新文件名");
    if (variableNames(a).isEmpty()) r.validate(a);
}
QJsonObject readTask(const Registry &r,const QString &file) {
    const auto task=parseObject(readFile(file,16*1024*1024));
    for (const auto &k:task.keys())
        if (k!="project" && k!="actions") fail("INVALID_TEMPLATE","未知模板字段 "+k);
    const auto project=task.value("project");
    if (project.isObject()) {
        auto props=project.toObject();
        if (props.contains("action")) fail("INVALID_TEMPLATE","project 不能包含 action");
        props["action"]="project.update";
        validateStep(r,props);
    } else if (!project.isUndefined() && (!project.isString() || project.toString().isEmpty()))
        fail("INVALID_TEMPLATE","project 须为新工程参数或 .lctpl / .lcproj 路径");
    const auto steps=task["actions"].toArray();
    if (steps.isEmpty() || steps.size()>10000) fail("INVALID_TEMPLATE","actions 需包含 1 至 10000 个操作");
    for (const auto &v:steps) validateStep(r,v.toObject());
    return task;
}
// Only convert fields declared by the registry. Text such as an episode
// number with leading zeroes is preserved in a string slot.
void normalize(const Registry &r,QJsonObject &a) {
    const auto &spec=r.get(a["action"].toString()).fields;
    for (auto i=a.begin();i!=a.end();++i) {
        const auto type=spec.value(i.key());
        const auto value=i.value().toString();
        if (type.startsWith("int") || type.startsWith("number")) {
            bool ok=false;
            const double num=value.toDouble(&ok);
            if (ok) i.value()=num;
        } else if (type.startsWith("bool") && (value=="true" || value=="false"))
            i.value()=value=="true";
        else if (type.startsWith("string") && (i.value().isDouble() || i.value().isBool()))
            i.value()=i.value().toVariant().toString();
    }
    r.validate(a);
}
QString destination(const QDir &dir,const QString &file) {
    auto clean=QDir::fromNativeSeparators(file);
    if (clean.trimmed().isEmpty() || clean.split('/').contains("..") || clean.contains(QChar::Null))
        fail("INVALID_OUTPUT","输出路径无效 "+file);
    QFileInfo info(dir.absoluteFilePath(clean));
    const auto parent=info.absoluteDir().canonicalPath();
    const auto rel=dir.relativeFilePath(parent);
    if (parent.isEmpty() || QDir::isAbsolutePath(rel) || rel==".." || rel.startsWith("../"))
        fail("INVALID_OUTPUT","输出目录不存在或位于批量输出目录之外 "+file);
    return QDir(parent).filePath(info.fileName());
}

QJsonObject executeTask(const Registry &r,Context &c,const QJsonObject &task,
                        const QJsonObject &values,const QDir *output=nullptr,const QDir &base=QDir()) {
    auto job=fill(task,values).toObject();
    const auto project=job.value("project");
    if (project.isString()) {
        auto file=base.absoluteFilePath(project.toString());
        useProject(c,readProject(c,file),file,values);
    } else {
        if (!project.isUndefined() && !project.isObject()) fail("INVALID_TEMPLATE","工程参数无效");
        auto init=project.toObject(); init["action"]="project.create";
        normalize(r,init);
        r.get("project.create").handler(c,init);
    }
    const auto steps=job["actions"].toArray();
    QJsonArray results;
    QMap<QString,QString> generated;
    for (int i=0;i<steps.size();++i) {
        auto step=steps.at(i).toObject();
        const auto key=step["action"].toString();
        try {
            if (c.cancelled && c.cancelled()) fail("CANCELLED","任务已取消");
            normalize(r,step);
            if (output) {
                const auto resultKey=saveAction(key)?"file":"output";
                for (const auto arg:{"file","lut","cover","output"}) {
                    if (!step.contains(arg) || !step[arg].isString()) continue;
                    const auto file=step[arg].toString();
                    if (QString(arg)==resultKey) {
                        const auto final=destination(*output,file);
                        generated.insert(file,final);
                        step[arg]=final;
                    } else if (!file.isEmpty() && !(QString(arg)=="lut" && file=="none"))
                        step[arg]=generated.value(file,base.absoluteFilePath(file));
                }
            }
            const auto data=r.get(key).handler(c,step);
            if (!output) results.append(QJsonObject{{"action",key},{"data",data}});
        } catch (Error &e) {e.index=i;e.action=key;throw;}
    }
    return {{"results",results},{"durationMs",c.p.duration()},{"count",steps.size()}};
}

QJsonObject runTemplate(const Registry &r,Context &c,const QJsonObject &args) {
    const auto file=absolute(args["file"].toString());
    const auto key=args["action"].toString();
    const auto values=args["values"].toObject();
    if (file.endsWith(".json",Qt::CaseInsensitive)) {
        const auto task=readTask(r,c.input(file));
        const auto names=variableNames(task);
        if (key=="template.variables") return {{"variables",names},{"count",names.size()}};
        checkVariables(names,values);
        return executeTask(r,c,task,values);
    }
    auto p=readProject(c,file);
    const auto names=variableNames(captions(p));
    if (key=="template.variables") return {{"variables",names},{"count",names.size()}};
    useProject(c,std::move(p),file,values);
    return inspect(c,{{"scope","summary"}});
}
QJsonObject createTemplate(const Registry &r,Context &c,const QJsonObject &args) {
    auto path=absolute(args["output"].toString());
    QByteArray bytes;
    QJsonArray names;
    if (args.contains("file")) {
        if (!path.endsWith(".json",Qt::CaseInsensitive)) fail("INVALID_TEMPLATE","任务模板请保存为 .json");
        const auto task=readTask(r,c.input(args["file"].toString()));
        bytes=QJsonDocument(task).toJson(); names=variableNames(task);
    } else {
        if (!path.endsWith(".lctpl",Qt::CaseInsensitive)) fail("INVALID_TEMPLATE","工程模板请保存为 .lctpl");
        bytes=serialize(c.p,path); names=variableNames(captions(c.p));
    }
    const auto staged=c.stage(path);
    if (!c.dry) writeBytes(staged,bytes);
    return {{"output",path},{"variables",names}};
}

const auto reportFormat=QStringLiteral("LumaCut.Series.1");
QJsonObject readReport(const QString &path) {
    const QFileInfo file(path);
    if (!file.isFile() || file.isSymLink() || file.suffix().toLower()!="json") fail("INVALID_REPORT","请选择 .json 系列制作报告");
    const auto obj=parseObject(readFile(path,16*1024*1024));
    if (obj["format"]!=reportFormat || QUuid(obj["id"].toString()).isNull() ||
        obj["rows"].toArray().isEmpty() || obj["rows"].toArray().size()>1000 ||
        obj["template"].toString().isEmpty() || obj["data"].toString().isEmpty() ||
        obj["outputDir"].toString().isEmpty() || obj["workingDir"].toString().isEmpty())
        fail("INVALID_REPORT","报告格式不正确");
    return obj;
}
QString pathKey(QString file) {
#ifdef Q_OS_WIN
    return file.toCaseFolded();
#else
    return file;
#endif
}
QString controlFile(const QString &path,const QJsonObject &report) {
    return path+"."+QUuid(report["id"].toString()).toString(QUuid::WithoutBraces)+".pause";
}
bool hasPause(const QString &path,const QJsonObject &report) {
    const auto marker=controlFile(path,report);
    if (!QFileInfo::exists(marker)) return false;
    if (QFileInfo(marker).isSymLink() || readFile(marker,64)!=report["id"].toString().toUtf8())
        fail("INVALID_REPORT","暂停标记异常");
    return true;
}
QJsonObject queueControl(Context &c,const QJsonObject &args) {
    const auto file=absolute(args["report"].toString());
    const auto report=readReport(file);
    const auto action=args["action"].toString();
    if (action=="queue.list") return report;
    if (report["state"]!="running" && report["state"]!="paused") fail("NOT_RUNNING","队列未运行，请使用 queue.retry");
    QLockFile live(file+".series.lock");
    live.setStaleLockTime(0);
    if (live.tryLock(0)) fail("NOT_RUNNING","进程已退出，请使用 queue.retry");
    const auto marker=controlFile(file,report);
    const bool pause=action=="queue.pause";
    if (!c.dry && hasPause(file,report)!=pause) {
        if (pause) {
            QFile f(marker);
            const auto id=report["id"].toString().toUtf8();
            if (!f.open(QIODevice::NewOnly|QIODevice::WriteOnly) || f.write(id)!=id.size() || !f.flush())
                fail("WRITE_FAILED","无法请求暂停");
        } else if (!QFile::remove(marker)) fail("WRITE_FAILED","无法移除暂停标记");
    }
    return {{"report",file},{"requested",pause?"pause":"resume"}};
}

// Each episode owns a new project and output transaction. The completed row
// is durably recorded inside publish(), so checkpoint failures roll back it.
struct Report {
    QString path;
    bool dry;
    QJsonObject doc;
    QJsonArray rows;
    QByteArray previous;
    void save(QString status) {
        int completed=0,failed=0;
        for (const auto &v:std::as_const(rows)) {
            const auto state=v.toObject().value("state");
            completed+=state=="completed" || state=="validated";
            failed+=state=="failed";
        }
        doc["rows"]=rows;doc["completed"]=completed;doc["failed"]=failed;
        doc["pending"]=rows.size()-completed-failed;doc["state"]=status;
        doc["ok"]=completed==rows.size();doc["updatedAt"]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        if (dry) return;
        const auto bytes=compact(doc);
        if (bytes.size()>16*1024*1024) fail("TOO_LARGE","报告超过 16 MiB，请分组执行");
        if (previous.isEmpty()) {
            Outputs initial(false);
            writeBytes(initial.reserve(path),bytes);
            initial.publish([]{});
        } else {
            if (QFileInfo(path).isSymLink() || readFile(path,16*1024*1024)!=previous)
                fail("REPORT_CHANGED","制作报告已在外部修改，停止写入 "+path);
            writeBytes(path,bytes);
        }
        previous=bytes;
    }
};

QJsonObject runSeries(const Registry &r,Context &parent,const QJsonObject &args) {
    const bool retry=args["action"]=="queue.retry";
    const auto oldPath=retry?absolute(args["report"].toString()):QString{};
    std::unique_ptr<QLockFile> replayLock;
    auto prior=retry?readReport(oldPath):QJsonObject{};
    if (retry && !parent.dry) {
        replayLock=std::make_unique<QLockFile>(oldPath+".series.lock");
        replayLock->setStaleLockTime(0);
        if (!replayLock->tryLock(0)) fail("QUEUE_BUSY","队列仍在执行，不能重试");
        prior=readReport(oldPath);
    }
    const auto options=retry?prior:args;
    const auto file=absolute(options["template"].toString());
    const auto data=absolute(options["data"].toString());
    const auto out=QFileInfo(absolute(options["outputDir"].toString(".")));
    const QDir cwd(options["workingDir"].toString(QDir::currentPath()));
    if (!cwd.exists() || !out.isDir() || out.canonicalFilePath().isEmpty() || !out.isWritable())
        fail("INVALID_OUTPUT","请指定现有可写目录，并保留任务原工作目录");
    const QDir dir(out.canonicalFilePath());
    const auto id=uid();
    const auto path=absolute(args[retry?"output":"report"].toString(dir.filePath("series-"+id+".json")));
    if (!path.endsWith(".json",Qt::CaseInsensitive)) fail("INVALID_REPORT","报告须为 .json 文件");
    Outputs(true).reserve(path);
    const auto task=readTask(r,file);
    const auto names=variableNames(task);
    const auto rows=readRows(data);
    const auto oldRows=prior["rows"].toArray();
    const auto signature=hash(compact(task));
    if (retry && (prior["templateHash"]!=signature || oldRows.size()!=rows.size()))
        fail("QUEUE_CHANGED","模板或行数已变，请重新启动批量任务");
    Report report{path,parent.dry,{{"format",reportFormat},{"id",id},{"template",file},{"data",data},
        {"templateHash",signature},{"report",path},{"workingDir",cwd.absolutePath()},{"outputDir",dir.path()},
        {"dryRun",parent.dry}}, {},{}};
    QSet<QString> used{pathKey(path)};
    int skipped=0;
    for (int i=0;i<rows.size();++i) {
        const auto fingerprint=hash(compact(rows.at(i).toObject()));
        auto row=retry?oldRows.at(i).toObject():QJsonObject{};
        if (row["state"]=="completed") {
            if (row["fingerprint"]!=fingerprint || row["index"].toInt(-1)!=i)
                fail("QUEUE_CHANGED",QString("已完成的第 %1 行发生变化，请使用新目录重新启动").arg(i+1));
            for (const auto &output:row["outputs"].toArray()) {
                const auto dest=destination(dir,output.toString());
                if (!QFileInfo::exists(dest)) fail("OUTPUT_MISSING","已完成的文件丢失 "+dest);
                used.insert(pathKey(dest));
            }
            ++skipped;
        } else row={{"index",i},{"fingerprint",fingerprint},{"state","pending"}};
        report.rows.append(row);
    }
    report.doc["skipped"]=skipped;
    if (retry) report.doc["previousReport"]=oldPath;
    QLockFile lock(path+".series.lock");
    lock.setStaleLockTime(0);
    if (!parent.dry && !lock.tryLock(0)) fail("QUEUE_BUSY","不能锁定制作报告");
    report.save("running");
    bool cancelled=false;
    for (int i=0;i<rows.size();++i) {
        auto row=report.rows.at(i).toObject();
        if (row["state"]=="completed") continue;
        if (!parent.dry && hasPause(path,report.doc)) {
            report.save("paused");
            while (hasPause(path,report.doc) && !parent.cancelled()) QThread::msleep(150);
            report.save("running");
        }
        if (parent.cancelled()) {cancelled=true;break;}
        QElapsedTimer timer;
        timer.start();
        QJsonArray outputs;
        try {
            Outputs files(parent.dry);
            Context c;
            c.dry=parent.dry;
            c.cancelled=parent.cancelled;
            c.progress=[&](int pct,QString message) {
                parent.progress(int((i*100+pct)/rows.size()),QString("第 %1/%2 集  %3").arg(i+1).arg(rows.size()).arg(message));
            };
            c.progress(0,"开始制作");
            c.stage=[&](const QString &name) {
                const auto dest=destination(dir,name);
                if (used.contains(pathKey(dest))) fail("DUPLICATE_OUTPUT","系列任务的输出重名 "+dest);
                auto staged=files.reserve(dest);
                outputs.append(dest);
                return staged;
            };
            c.input=[&](QString name){return files.input(name);};
            c.planned=[&](QString name){return files.planned(name);};
            c.control=[&](const QJsonObject &cmd) {
                const auto dest=cmd["file"].toString();
                if (!saveAction(cmd["action"].toString()) || !dest.endsWith(".lcproj",Qt::CaseInsensitive))
                    fail("INVALID_OUTPUT","请为每集指定新的 .lcproj 工程路径");
                const auto staged=c.stage(dest);
                const auto bytes=serialize(c.p,dest);
                if (!c.dry) writeBytes(staged,bytes);
                return QJsonObject{{"file",dest}};
            };
            const auto values=rows.at(i).toObject();
            checkVariables(names,values);
            executeTask(r,c,task,values,&dir,cwd);
            if (outputs.isEmpty()) fail("MISSING_OUTPUT","请在系列模板中添加保存工程或导出操作");
            serialize(c.p,"validate.lcproj");
            if (parent.cancelled()) fail("CANCELLED","已取消制作");
            row["state"]=parent.dry?"validated":"completed";
            row["outputs"]=outputs;
            row["durationMs"]=c.p.duration();
            row["elapsedMs"]=timer.elapsed();
            report.rows[i]=row;
            files.publish([&]{report.save("running");});
            for (const auto &output:std::as_const(outputs)) used.insert(pathKey(output.toString()));
        } catch (const Error &e) {
            if (e.code=="CANCELLED") {cancelled=true;break;}
            row["state"]="failed";
            row.remove("outputs");
            row["error"]=QJsonObject{{"code",e.code},{"message",e.message.left(2048)},{"action",e.action},{"index",e.index}};
            row["elapsedMs"]=timer.elapsed();
            report.rows[i]=row;
            report.save("running");
        }
    }
    if (cancelled && !parent.dry && hasPause(path,report.doc)) QFile::remove(controlFile(path,report.doc));
    report.save(cancelled?"cancelled":"completed");
    if (cancelled) fail("CANCELLED","任务已取消，可从制作报告重试 "+path);
    if (!report.doc["ok"].toBool()) report.save("partial");
    return report.doc;
}
} // namespace

void registerSeries(Registry &r) {
    r.add("template.create","校验 file JSON 任务并保存模板，省略 file 则将当前工程另存为 .lctpl。占位符写为 {{变量名}}。",
          {{"file","string"},{"output","string!"}},[&r](Context &c,const QJsonObject &a){return createTemplate(r,c,a);},false);
    r.add("template.variables","列出任务或工程模板中的变量名。",{{"file","string!"}},
          [&r](Context &c,const QJsonObject &a){return runTemplate(r,c,a);},false);
    r.add("template.apply","用 values 填充 JSON 或 .lctpl 模板，新建当前会话工程并执行模板操作。",
          {{"file","string!"},{"values","object"}},[&r](Context &c,const QJsonObject &a){return runTemplate(r,c,a);});
    r.add("template.replace","替换当前工程字幕与标题中的 {{变量名}}。",{{"values","object!"}},
          [](Context &c,const QJsonObject &a){return replaceText(c.p,a["values"].toObject());});
    const Fields fragment{{"file","string!"},{"values","object"}};
    r.add("template.intro","在主轨开头插入 .lctpl 或 .lcproj，并同步移动其他轨道。",fragment,insertFragment);
    r.add("template.outro","在主轨末尾追加 .lctpl 或 .lcproj。",fragment,insertFragment);
    r.add("preset.apply","将 .lcfx 特效预设应用到同类片段，按时长调整关键帧。",{{"file","string!"},{"id","string!"}},applyPreset);
    auto run=[&r](Context &c,const QJsonObject &a){return runSeries(r,c,a);};
    r.add("batch.run","按 JSON 模板与 CSV、JSON 或 XLSX 数据表制作系列。逐集提交，报告 ok=false 表示存在失败，预演不写文件。",
          {{"template","string!"},{"data","string!"},{"outputDir","string"},{"report","string"}},run,false);
    r.add("queue.retry","读取上次报告，只重试失败或未完成的行。原报告保留，output 可指定新报告名。",
          {{"report","string!"},{"output","string"}},run,false);
    const Fields report{{"report","string!"}};
    r.add("queue.list","读取系列制作报告，列出每行的状态、错误和输出。",report,queueControl,false);
    r.add("queue.pause","请求在本集完成后暂停队列，可跨进程调用。",report,queueControl,false);
    r.add("queue.resume","继续已暂停的队列，进程退出请使用 queue.retry。",report,queueControl,false);
}
} // namespace cli
