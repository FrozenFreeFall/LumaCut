#include "Cli.h"
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QDebug>

namespace {
void put(QString file,QByteArray bytes) {
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes)!=bytes.size()) qFatal("fixture write failed");
}
void require(bool condition,int line) {
    if (!condition) qFatal("series test failed at line %d",line);
}
#define CHECK(x) require((x),__LINE__)
}

int main(int argc,char **argv) {
    QGuiApplication app(argc,argv);
    QTemporaryDir temp;
    const auto cwd=QDir::currentPath();
    CHECK(temp.isValid() && QDir::setCurrent(temp.path()) && QDir().mkdir("output"));
    qputenv("LUMACUT_CLI_HOME",temp.path().toUtf8());
    try {
        cli::Registry registry;
        auto call=[&](QJsonObject request,bool dry=false) {return cli::execute(registry,request,"series",dry);};
        auto rejected=[&](const QJsonObject &a,QString expected) {
            try {call(a);return false;} catch (const cli::Error &e) {return e.code==expected;}
        };
        put("task.json",R"({"project":{"width":640,"height":360},"actions":[
            {"action":"title.add","text":"{{title}}","duration":"{{duration}}"},
            {"action":"subtitle.add","text":"{{body}}","duration":"{{duration}}"},
            {"action":"project.save","file":"{{episode}}.lcproj"},
            {"action":"subtitle.export","output":"{{episode}}.srt"}]})");
        auto info=call({{"action","template.create"},{"file","task.json"},{"output","series.json"}});
        CHECK(info["variables"].toArray().size()==4);
        CHECK(call({{"action","template.variables"},{"file","series.json"}})["variables"]==info["variables"]);
        const auto head=QByteArray("episode,title,body,duration\r\n01,\"春天,来了\",\"一行\n二行\",800\r\n");
        put("rows.csv",head+"02,,缺标题,1200\r\n");
        QJsonObject request{{"action","batch.run"},{"template","series.json"},{"data","rows.csv"},
                            {"report","status.json"},{"outputDir","output"}};
        auto dry=call(request,true);
        CHECK(dry["failed"]==1 && dry["completed"]==1 && !QFile::exists("status.json") && !QFile::exists("output/01.lcproj"));
        auto report=call(request);
        CHECK(report["state"]=="partial" && report["completed"]==1 && report["failed"]==1);
        CHECK(QFile::exists("output/01.srt") && !QFile::exists("output/02.lcproj"));
        Project p;
        QString err;
        CHECK(p.load("output/01.lcproj",err) && p.clips.size()==2 && p.duration()==800);
        CHECK(p.clips.first().caption=="春天,来了");
        auto saved=cli::readFile("output/01.lcproj");
        const auto original=cli::readFile("status.json");
        put("rows.csv",head+"02,夏天,修复标题,1200\r\n");
        auto result=call({{"action","queue.retry"},{"report","status.json"},{"output","new.json"}});
        CHECK(result["completed"]==2 && result["ok"]==true && result["skipped"]==1);
        CHECK(cli::readFile("status.json")==original && cli::readFile("output/01.lcproj")==saved);
        CHECK(call({{"action","queue.list"},{"report","new.json"}})["state"]=="completed");
        CHECK(QFile::exists("output/02.lcproj") && QFile::exists("output/02.srt"));
        put("output/03.srt","untouched");
        put("rows.json",R"([{"episode":"03","title":"已占用","body":"保护旧输出","duration":920},
             {"episode":"../04","title":"非法路径","body":"检查目录","duration":1000},
             {"episode":"05","title":"有效","body":"仍然执行","duration":500}])");
        request["data"]="rows.json";request["report"]="more.json";
        result=call(request);
        CHECK(result["failed"]==2 && result["completed"]==1);
        CHECK(cli::readFile("output/03.srt")=="untouched" && !QFile::exists("output/03.lcproj"));
        CHECK(!QFile::exists("04.lcproj") && QFile::exists("output/05.srt"));
        put("unsafe.json",R"({"actions":[{"action":"template.apply","file":"unsafe.json"}]})");
        CHECK(rejected({{"action","template.apply"},{"file","unsafe.json"}},"INVALID_TEMPLATE"));
        auto values=QJsonObject{{"episode","06"},{"title","甲"},{"body","乙"},{"duration",500}};
        call({{"action","template.apply"},{"file","series.json"},{"values",values}});
        CHECK(QFile::exists("06.lcproj") && QFile::exists("06.srt"));
        call({{"action","project.create"}});
        call({{"action","title.add"},{"text","第 {{index}} 集"}});
        call({{"action","template.create"},{"output","title.lctpl"}});
        call({{"action","template.apply"},{"file","title.lctpl"},{"values",QJsonObject{{"index",3}}}});
        call({{"action","project.saveAs"},{"file","result.lcproj"}});
        CHECK(p.load("result.lcproj",err) && p.clips.first().caption=="第 3 集");
    } catch (const cli::Error &e) {
        qCritical()<<e.code<<e.message<<e.action;
        return 1;
    }
    QDir::setCurrent(cwd);
    return 0;
}
