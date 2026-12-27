#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QDir>
#include <QTemporaryDir>
#include <QProcess>
using Obj=QJsonObject;
#define CHECK(x) do {if(!(x)) {qCritical()<<__LINE__<<#x;return 1;}} while(0)
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    qputenv("LUMACUT_CLI_HOME",temp.path().toUtf8());
    auto exe=app.applicationDirPath()+"/LumaCut-CLI";
    for(int mode=0;mode<3;++mode) {
        QProcess proc;
        QStringList args={"mcp","--root",temp.path()};
        if(mode==1) args<<"--read-only";
        if(mode==2) args<<"--allow"<<"inspect,title.add";
        proc.start(exe,args);
        CHECK(proc.waitForStarted());
        int id=0;
        auto rpc=[&](QString name,Obj params=Obj{},bool notify=false) {
            Obj message{{"jsonrpc","2.0"},{"method",name},{"params",params}};
            if(!notify) message["id"]=++id;
            proc.write(QJsonDocument(message).toJson(QJsonDocument::Compact)+'\n');
            if(notify) return Obj{};
            while(!proc.canReadLine()) {
                if(!proc.waitForReadyRead(6000)) {qCritical()<<proc.readAllStandardError();return Obj{};}
            }
            return QJsonDocument::fromJson(proc.readLine()).object();
        };
        auto call=[&](QString key,Obj a=Obj{}) {
            return rpc("tools/call",{{"name","lumacut_"+key},{"arguments",a}})["result"].toObject()["structuredContent"].toObject();
        };
        CHECK(rpc("tools/list").contains("error"));
        CHECK(rpc("initialize",{{"protocolVersion","2025-06-18"}})["result"].toObject()["protocolVersion"]=="2025-06-18");
        rpc("notifications/initialized",{},true);
        const auto list=rpc("tools/list")["result"].toObject()["tools"].toArray();
        CHECK(!list.isEmpty());
        QStringList names;
        for(const auto &value:list) {
            auto tool=value.toObject();
            names<<tool["name"].toString();
            CHECK(!tool["inputSchema"].toObject()["properties"].toObject().contains("action"));
        }
        CHECK(names.contains("lumacut_inspect") && !names.contains("lumacut_desktop_apply"));
        CHECK(names.contains("lumacut_title_add")==(mode!=1));
        if(mode==2) CHECK(names.size()==2);
        CHECK(call("inspect")["success"].toBool());
        if(mode==0) {
            CHECK(call("project_create")["success"].toBool());
            CHECK(call("title_add",{{"dryRun",true},{"text","预演"}})["success"].toBool());
            CHECK(call("inspect")["data"].toObject()["clipCount"]==0);
            CHECK(call("title_add",{{"text","第一句"}})["success"].toBool());
            CHECK(call("inspect")["data"].toObject()["clipCount"]==1);
            CHECK(call("project_saveAs",{{"file","../outside.lcproj"}})["error"].toObject()["code"]=="OUTSIDE_WORKSPACE");
            const Obj forbidden{{"action","project.saveAs"},{"file","../outside.lcproj"}};
            CHECK(call("run",{{"actions",QJsonArray{forbidden}}})["error"].toObject()["code"]=="OUTSIDE_WORKSPACE");
            CHECK(call("project_saveAs",{{"file","output.lcproj"}})["success"].toBool());
            CHECK(QFileInfo::exists(temp.filePath("output.lcproj")));
        }
        proc.closeWriteChannel();
        CHECK(proc.waitForFinished()&&proc.exitCode()==0);
    }
    return 0;
}
