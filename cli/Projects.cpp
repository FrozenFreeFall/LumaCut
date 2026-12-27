#include "Cli.h"
#include "Exporter.h"
#include "MediaReader.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

namespace cli {
void identifyMedia(Context &ctx) {
    ctx.mediaIds.clear();
    QSet<QString> taken;
    for (auto &m:ctx.p.library) {
        if (taken.contains(m.id)) m.id.clear();
        if (!m.id.isEmpty()) taken.insert(m.id);
    }
    int i=0;
    for (auto &m:ctx.p.library) {
        if (m.id.isEmpty()) {
            do { m.id=QString("m%1").arg(++i,3,10,QChar('0')); } while (taken.contains(m.id));
            taken.insert(m.id);
        }
        ctx.mediaIds.append(m.id);
    }
}

namespace {
QJsonObject configure(Context &ctx,const QJsonObject &a) {
    if (a["action"]=="project.create") {
        ctx.p=Project{};
        ctx.file.clear();ctx.revision.clear();ctx.name="未命名工程";ctx.mediaIds.clear();
    }
    ctx.name=a["name"].toString(ctx.name);
    if (ctx.name.size()>256) fail("INVALID_ARGUMENT","工程名不能超过 256 字符");
    auto &p=ctx.p;
    p.width=a["width"].toInt(p.width);
    p.height=a["height"].toInt(p.height);
    p.fps=a["fps"].toInt(p.fps);
    p.ripple=a["ripple"].toBool(p.ripple);
    p.background=a["background"].toString(p.background);
    p.blurBackground=a["blurBackground"].toBool(p.blurBackground);
    if (p.width%2 || p.height%2 || !QRegularExpression("^#[0-9a-fA-F]{6}$").match(p.background).hasMatch())
        fail("INVALID_PROJECT","画布尺寸须为偶数，背景色使用 #RRGGBB");
    return inspect(ctx,{{"scope","summary"}});
}

QJsonObject openProject(Context &ctx,const QJsonObject &a) {
    const auto file=absolute(a["file"].toString());
    if (!file.endsWith(".lcproj",Qt::CaseInsensitive)) fail("INVALID_PATH","请指定 .lcproj 工程");
    const auto input=ctx.input(file);
    if (ctx.planned(file)) fail("UNCOMMITTED_PROJECT","请在任务提交后再打开新工程");
    QString error;
    const auto bytes=readFile(input);
    if (!ctx.p.deserialize(file,bytes,error)) fail("INVALID_PROJECT",error);
    checkWorkspace(ctx.p);
    identifyMedia(ctx);
    ctx.name=QFileInfo(file).completeBaseName();
    ctx.file=a["action"]=="project.restore"?QString{}:file;
    ctx.revision=ctx.file.isEmpty()?QString{}:QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
    return inspect(ctx,{{"scope","summary"}});
}

QJsonObject control(Context &ctx,const QJsonObject &a) {return ctx.control(a);}
}

void registerProjects(Registry &r) {
    const Fields settings{{"name","string"},{"width","int[64,4096]"},{"height","int[64,4096]"},
        {"fps","int[1,60]"},{"background","string"},{"blurBackground","bool"},{"ripple","bool"}};
    r.add("project.create","建立当前会话的空工程。默认 1920×1080、30 fps，尺寸为偶数。",settings,configure);
    r.add("project.update","修改当前工程参数。背景颜色使用 #RRGGBB。",settings,configure);
    r.add("project.open","打开 .lcproj 并记录磁盘版本，保留离线素材引用。",{{"file","string!"}},openProject);
    r.add("project.restore","从备份 .lcproj 恢复为未关联磁盘文件的工程，原备份保持不变。",{{"file","string!"}},openProject);
    r.add("project.save","保存到已关联的路径，或指定新 .lcproj 另存。",{{"file","string"}},control);
    r.add("project.saveAs","另存为新的 .lcproj，后续保存使用新路径。",{{"file","string!"}},control);
    r.add("project.backup","写入新的备份 .lcproj，保持原工程路径。",{{"file","string!"}},control,false);
    r.add("undo","撤销上一次编辑或整组批量操作。",{},control);
    r.add("redo","重做撤销的编辑。",{},control);
    r.add("checkpoint","创建具名还原点。",{{"name","string!"}},control);
    r.add("rollback","恢复到本会话的具名还原点。",{{"name","string!"}},control);
    r.add("history","列出当前会话的撤销、重做数量和还原点。",{},control,false);
    r.add("help","列出命令或查看单项用法。",{{"command","string"}},[&r](Context &,const QJsonObject &a)->QJsonObject {
        if (a.contains("command")) return r.schema(a["command"].toString());
        QJsonObject actions;
        for (auto it=r.commands.begin();it!=r.commands.end();++it) actions.insert(it.key(),it->description);
        return {{"usage","LumaCut-CLI <action> [--key value] [--session name] [--job name] [--dry-run] [--json]"},
            {"timeUnit","ms"},{"commands",actions},
            {"examples",QJsonArray{"project create --width 1280 --height 720","media import --file source.mp4",
                "clip add --media m001 --track V1","inspect","validate --file task.json","run --file task.json"}}};
    },false);
    r.add("schema","返回 JSON Schema，command 可选，使用点号命令。",{{"command","string"}},
        [&r](Context &,const QJsonObject &a){return r.schema(a["command"].toString());},false);
    r.add("version","查询程序版本。",{},[](Context &,const QJsonObject &)->QJsonObject{
        return {{"version",LUMA_VERSION},{"protocol",1}};
    },false);
    r.add("capabilities","列出命令、限制及本机依赖，probe=true 实测编码器。",{{"probe","bool"}},
        [&r](Context &,const QJsonObject &a)->QJsonObject{
        const auto ffmpeg=toolPath("ffmpeg");
        const auto whisper=QCoreApplication::applicationDirPath()+"/whisper/";
        const auto cli=qEnvironmentVariable("LUMACUT_WHISPER_CLI",whisper+"whisper-cli.exe");
        const auto model=qEnvironmentVariable("LUMACUT_WHISPER_MODEL",whisper+"ggml-tiny.bin");
        QJsonObject info{{"version",LUMA_VERSION},{"protocol",1},{"projectVersion",4},{"timeUnit","ms"},
            {"maxTracks",Project::maxTracks},{"maxActions",10000},{"commands",QJsonArray::fromStringList(r.commands.keys())},
            {"ffmpeg",ffmpeg},{"ffprobe",toolPath("ffprobe")},{"speech",QFileInfo(cli).isExecutable() && QFileInfo(model).isFile()},
            {"whisper",cli},{"model",model},{"modes",QJsonArray{"single","run","interactive","mcp"}}};
        if (a["probe"].toBool()) info["encoders"]=QJsonArray::fromStringList(Exporter::availableEncoders(ffmpeg));
        return info;
    },false);
    // Transport commands are handled before an editing transaction is opened.
    r.add("mcp","启动 MCP stdio 服务，--root 指定工作区，--allow 可限定命令，--read-only 限制为查询。",{{"root","string"},{"allow","string"},{"channel","string"},{"readOnly","bool"}}, {},false);
    r.add("interactive","按行接收 JSON 请求，每行返回一个 JSON 对象，EOF 结束。",{}, {},false);
    r.add("run","执行 JSON 任务，file=- 从标准输入读取。",{{"file","string!"}}, {},false);
    r.add("validate","预演 JSON 任务，检查参数、素材、轨道与输出路径。",{{"file","string!"}}, {},false);
    r.add("dry-run","预演 JSON 任务，等同 validate。",{{"file","string!"}}, {},false);
    r.add("progress","查询 --job 指定的任务，省略时查询当前会话的默认任务。",{{"job","string"}}, {},false);
    r.add("cancel","请求停止同一会话指定的任务。",{{"job","string"}}, {},false);
}
}
