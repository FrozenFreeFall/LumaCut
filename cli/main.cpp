#include "Cli.h"
#include "Mcp.h"
#include <QDir>
#include <QGuiApplication>
#include <QJsonDocument>
#include <iostream>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace {
using namespace cli;
constexpr int maxRequest=16*1024*1024;

void print(const QJsonObject &response) {
    QByteArray line=QJsonDocument(response).toJson(QJsonDocument::Compact)+'\n';
#ifdef Q_OS_WIN
    DWORD mode=0;
    const auto out=GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetConsoleMode(out,&mode)) {
        const auto text=QString::fromUtf8(line);
        for (int i=0;i<text.size();) {
            DWORD sent=0;
            if (!WriteConsoleW(out,text.utf16()+i,DWORD(qMin<qsizetype>(8192,text.size()-i)),&sent,nullptr) || !sent) break;
            i+=int(sent);
        }
        return;
    }
#endif
    std::cout.write(line.constData(),line.size()).flush();
}

int errorJson(const Error &e,QString action,QJsonValue requestId=QJsonValue::Undefined) {
    QJsonObject detail{{"code",e.code},{"message",e.message}};
    if (e.index>=0) detail["index"]=e.index;
    if (!e.action.isEmpty()) detail["action"]=e.action;
    print({{"success",false},{"action",action},{"error",detail},{"requestId",requestId}});
    if (e.code=="CANCELLED") return 130;
    if (e.code.contains("LOCKED") || e.code=="SESSION_BUSY" || e.code=="PROJECT_CHANGED") return 3;
    return 2;
}

QByteArray readStdin() {
    QByteArray bytes;
    char buf[16384];
    while (std::cin.read(buf,sizeof(buf)) || std::cin.gcount()) {
        bytes.append(buf,std::cin.gcount());
        if (bytes.size()>maxRequest) fail("TOO_LARGE","任务 JSON 超过 16 MB");
    }
    return bytes;
}

int dispatch(const Registry &reg,QJsonObject request,QString session,bool dry,bool interactive) {
    auto requestId=request.take("requestId");
    auto action=request.value("action").toString(request.contains("actions")?"run":"");
    try {
        if (request.contains("session")) {
            if (!request["session"].isString()) fail("INVALID_ID","session 应为字符串");
            session=request.take("session").toString();
        }
        if (request.contains("dryRun")) {
            if (!request["dryRun"].isBool()) fail("INVALID_ARGUMENT","dryRun 应为布尔值");
            dry=request.take("dryRun").toBool() || dry;
        }
        auto job=request.take("job");
        if (!job.isUndefined() && !job.isString()) fail("INVALID_ID","job 应为字符串");
        if (action=="run" || action=="validate" || action=="dry-run") {
            dry=dry || action!="run";
            if (request.contains("actions")) request.remove("action");
            else {
                reg.validate(request);
                const auto file=request["file"].toString();
                if (file=="-" && interactive) fail("INVALID_TASK","交互模式请将任务放在同一行");
                request=parseObject(file=="-"?readStdin():readFile(file,maxRequest));
                if (!request.contains("actions")) fail("INVALID_TASK","任务需要 actions 数组");
                if (request.contains("job")) fail("UNKNOWN_ARGUMENT","请使用 --job 指定任务名称");
            }
        }
        if (!job.isUndefined()) request["job"]=job;
        auto data=execute(reg,request,session,dry);
        print({{"success",true},{"action",action},{"data",data},{"session",session},
               {"dryRun",dry},{"requestId",requestId}});
        return 0;
    } catch (const Error &e) {return errorJson(e,action,requestId);}
    catch (const std::exception &e) {return errorJson({"INTERNAL",QString::fromUtf8(e.what()),-1,{}},action,requestId);}
}

int run(QStringList args) {
    Registry reg;
    QString session="default",job;
    bool dry=false;
    for (int i=0;i<args.size();) {
        auto option=args.at(i);
        auto flag=option.section('=',0,0);
        if (option=="--json" || option=="--dry-run") {
            if (option=="--dry-run") dry=true;
            args.removeAt(i);
        } else if (flag=="--session" || flag=="--job") {
            args.removeAt(i);
            const auto value=option.contains('=')?option.section('=',1):i<args.size()?args.takeAt(i):QString{};
            if (value.isEmpty() || value.startsWith("--")) fail("MISSING_ARGUMENT","请指定 "+flag);
            if (flag=="--session") session=value;else job=value;
        } else ++i;
    }
    if (args.value(0)=="mcp") return serveMcp(reg,args.mid(1),session,dry,print);
    auto a=reg.arguments(args);
    if (a["action"]=="interactive") {
        reg.validate(a);
        std::string line;
        while (std::getline(std::cin,line)) {
            try {
                if (line.size()>size_t(maxRequest)) fail("TOO_LARGE","单行 JSON 超过 16 MB");
                if (line.empty()) continue;
                auto req=parseObject(QByteArray::fromStdString(line));
                if (!job.isEmpty() && !req.contains("job")) req["job"]=job;
                dispatch(reg,req,session,dry,true);
            } catch (const Error &e) { errorJson(e,"interactive"); }
        }
        return 0;
    }
    if (!job.isEmpty()) a["job"]=job;
    return dispatch(reg,a,session,dry,false);
}
}

int main(int argc,char **argv) {
    QStringList args;
#ifdef Q_OS_WIN
    Q_UNUSED(argc);
    int count=0;
    auto wide=CommandLineToArgvW(GetCommandLineW(),&count);
    for (int i=1;i<count;++i) args<<QString::fromWCharArray(wide[i]);
    if (wide) LocalFree(wide);
    _setmode(_fileno(stdout),_O_BINARY);
    _setmode(_fileno(stdin),_O_BINARY);
    // Use the same native font database as the editor, without creating a
    // window. The generic offscreen backend misses system TTC families.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","windows");
    if (qgetenv("QT_QPA_PLATFORM")=="offscreen" && qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR",QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts").toUtf8());
#else
    for (int i=1;i<argc;++i) args<<QString::fromLocal8Bit(argv[i]);
    qputenv("QT_QPA_PLATFORM","offscreen");
#endif
    // Keep Qt's own flags separate from edit parameters such as --name.
    int one=1;
    char *qtArgs[]={argv[0],nullptr};
    QGuiApplication app(one,qtArgs);
    app.setOrganizationName("LumaCut");
    app.setApplicationName("LumaCut-CLI");
    app.setApplicationVersion(LUMA_VERSION);
    try { return run(args); }
    catch (const cli::Error &e) {return errorJson(e,args.value(0));}
    catch (const std::exception &e) {return errorJson({"INTERNAL",QString::fromUtf8(e.what()),-1,{}},args.value(0));}
}
