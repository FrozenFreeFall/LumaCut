#include "Types.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QTemporaryDir>
#include <stdexcept>

namespace {
using Object=QJsonObject;
void expect(bool ok, const QString &msg) {
    if (!ok) throw std::runtime_error(msg.toStdString());
}
QByteArray read(const QString &path) {
    QFile file(path);
    expect(file.open(QIODevice::ReadOnly),path);
    return file.readAll();
}
Object parse(const QByteArray &s) {
    auto doc=QJsonDocument::fromJson(s);
    expect(doc.isObject(),"Expected JSON object: "+QString::fromUtf8(s.left(500)));
    return doc.object();
}
QString exe() {
    return QCoreApplication::applicationDirPath()+"/LumaCut-CLI"
#ifdef Q_OS_WIN
        ".exe"
#endif
        ;
}
Object invoke(QStringList args, const QByteArray &input={}, const QString &error={}, int code=0) {
    QProcess child;
    child.start(exe(),args);
    expect(child.waitForStarted(),child.errorString());
    if (!input.isEmpty()) child.write(input);
    child.closeWriteChannel();
    expect(child.waitForFinished(15000),"Timeout "+args.join(' '));
    const auto bytes=child.readAllStandardOutput();
    auto response=parse(bytes);
    expect(child.exitStatus()==QProcess::NormalExit && child.exitCode()==code &&
           response.value("success").toBool()==error.isEmpty() &&
           response.value("error").toObject().value("code").toString()==error,
           args.join(' ')+" "+QString::fromUtf8(bytes.left(500))+" "+QString::fromUtf8(child.readAllStandardError().right(500)));
    return response.value(error.isEmpty()?"data":"error").toObject();
}
void interactive() {
    QProcess child;
    child.start(exe(),{"interactive","--json","--session","lines"});
    expect(child.waitForStarted(),"interactive");
    auto request=[&](const QByteArray &line) {
        child.write(line+"\n");
        while (!child.canReadLine())
            expect(child.waitForReadyRead(5000),"No interactive result");
        return parse(child.readLine());
    };
    expect(!request("{").value("success").toBool(),"malformed line accepted");
    const auto first=request(R"({"action":"project.create","name":"交互工程","requestId":1})");
    expect(first.value("requestId")==1 && first.value("data").toObject()["name"]=="交互工程","UTF-8 create");
    expect(request(R"({"action":"project.update","width":801,"requestId":"bad"})").value("requestId")=="bad","errors must echo ids");
    const auto batch=request(R"({"actions":[{"action":"project.update","width":800},{"action":"inspect"}],"requestId":5})");
    expect(batch.value("success")==true && batch.value("data").toObject()["count"]==2,"inline batch");
    expect(request(R"({"action":"inspect","scope":"summary"})").value("data").toObject()["width"]==800,"state lost");
    child.closeWriteChannel();
    expect(child.waitForFinished(5000) && child.exitCode()==0 && child.readAllStandardOutput().isEmpty(),"interactive EOF");
}

void session() {
    const QString file="工程 A.lcproj";
    auto summary=[] {return invoke({"inspect","--scope","summary"});};
    invoke({"project","create","--width","640","--height","360","--name","夏日 回忆"});
    expect(summary()["name"]=="夏日 回忆","Unicode session");
    invoke({"subtitle.add","--text","测试字幕","--end","1200","--id","s1"});
    const auto review=invoke({"dry-run","--file","-"},R"({"actions":[
        {"action":"title.add","text":"片头"},{"action":"title.add","text":"副标题"},
        {"action":"subtitle.add","text":"第二条","start":100,"end":900},
        {"action":"project.check"}]})");
    const auto issues=review["results"].toArray().last().toObject()["data"].toObject()["issues"].toArray();
    int conflicts=0;
    for (const auto &issue:issues)
        if (issue.toObject()["code"]=="SUBTITLE_OVERLAP") ++conflicts;
    expect(conflicts==1,"Title cards must be excluded from overlapping caption checks");
#ifdef Q_OS_WIN
    const auto fonts=QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/msyh.ttc");
    if (QFile::exists(fonts) && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        expect(invoke({"project.check"})["ok"]==true,"Windows TTC font missing from CLI");
#endif
    invoke({"project","save","--file",file});
    const auto original=read(file);
    QString error;
    Project gui;
    expect(gui.load(file,error) && gui.width==640 && gui.clips.size()==1 && gui.clips[0].caption=="测试字幕","GUI roundtrip "+error);
    invoke({"checkpoint","--name","before"});
    invoke({"project.update","--width","1280","--dry-run"});
    expect(summary()["width"]==640,"dry run changed session");
    const auto task=R"({"actions":[{"action":"project.update","width":1280},{"action":"project.update","height":720},{"action":"project.saveAs","file":"b.lcproj"}]})";
    invoke({"validate","--file","-"},task);
    expect(!QFile::exists("b.lcproj") && summary()["height"]==360,"validation changed files");
    invoke({"run","--file","-"},task);
    invoke({"undo"});
    expect(summary()["width"]==640 && summary()["height"]==360,"undo must cover entire batch");
    invoke({"redo"});
    expect(summary()["width"]==1280 && summary()["height"]==720,"redo");
    invoke({"rollback","--name","before"});
    expect(summary()["width"]==640 && summary()["file"].toString().endsWith("/b.lcproj"),"rollback switched output");
    invoke({"project.save"});
    expect(read(file)==original && gui.load("b.lcproj",error) && gui.width==640,"wrong project overwritten");
    invoke({"project.backup","--file","backup.lcproj"});
    expect(summary()["file"].toString().endsWith("/b.lcproj"),"backup changed destination");
    invoke({"project.create","--width","800"});
    invoke({"rollback","--name","before"},{},"UNKNOWN_CHECKPOINT",2);
    invoke({"project.restore","--file","backup.lcproj"});
    expect(summary()["file"]=="" && summary()["width"]==640,"restored file still linked");
    invoke({"project.open","--file",file});
    invoke({"project.saveAs","--file","backup.lcproj"},{},"OUTPUT_EXISTS",2);
    QLockFile lock(file+".lock");
    expect(lock.tryLock(),"lock setup");
    invoke({"project.save"},{},"PROJECT_LOCKED",3);
    lock.unlock();
    QFile edit(file);
    expect(edit.open(QFile::Append) && edit.write("\n")==1,"external edit");
    edit.close();
    invoke({"project.save"},{},"PROJECT_CHANGED",3);
    expect(read(file)==original+"\n","external change lost");
    invoke({"project.open","--file",file});
    auto detail=invoke({"run","--file","-"},R"({"actions":[
        {"action":"project.update","width":896},{"action":"project.save"},
        {"action":"subtitle.export","output":"partial.srt"},{"action":"project.backup","file":"partial.lcproj"},
        {"action":"clip.delete","id":"missing"}]})","UNKNOWN_CLIP",2);
    expect(detail["index"]==4 && detail["action"]=="clip.delete","bad error location");
    expect(summary()["width"]==640 && read(file)==original+"\n" && !QFile::exists("partial.lcproj") &&
           !QFile::exists("partial.srt") && QDir(".").entryList({".lumacut-cli-*"},QDir::Dirs|QDir::Hidden).isEmpty(),
           "failed transaction left changes");
    invoke({"run","--file","-"},R"({"actions":[{"action":"run","file":"-"}]})","INVALID_ACTION",2);
    invoke({"validate","--file","-"},R"({"actions":[{"action":"project.create","widht":960}]})","UNKNOWN_ARGUMENT",2);
    invoke({"project.create","--name",QString(257,'a')},{},"INVALID_ARGUMENT",2);
    invoke({"project.update","--width","not-a-number"},{},"INVALID_ARGUMENT",2);
    expect(summary()["width"]==640,"wrong session");
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir temp;
    const auto saved=QDir::currentPath();
    if (!temp.isValid() || !QDir::setCurrent(temp.path())) return 1;
    qputenv("LUMACUT_CLI_HOME",temp.filePath("state").toUtf8());
    qputenv("LUMACUT_CACHE_DIR",temp.filePath("cache").toUtf8());
    int result=0;
    try {
        const auto schema=invoke({"schema"});
        expect(schema==parse(read(QStringLiteral(LUMA_TEST_ROOT "/../schema.json"))),"schema.json is out of date");
        const auto cap=invoke({"capabilities"});
        expect(invoke({"--version"})["version"]==cap["version"],"version mismatch");
        expect(cap["commands"].toArray().size()==schema["$defs"].toObject()["action"].toObject()["oneOf"].toArray().size(),
               "command count mismatch");
        expect(invoke({"clip","trim","--help"})==invoke({"schema","clip.trim"}),"help/schema mismatch");
        session();
        interactive();
    } catch (const std::exception &e) {qCritical()<<e.what();result=1;}
    QDir::setCurrent(saved);
    return result;
}
