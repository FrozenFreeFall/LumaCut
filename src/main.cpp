#include "Editor.h"
#include "ProjectTools.h"
#include "Style.h"
#include <QApplication>
#include <QLibraryInfo>
#include <QScreen>
#include <QTranslator>
#include <QSettings>
#ifdef Q_OS_WIN
#include <windows.h>
#include <QDir>
#include <QFileInfo>
#include <QMediaPlayer>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include "Timeline.h"
namespace {
// Exercise the executable from the extracted installer without loading the
// user's preferences, claiming an existing draft, or showing a window.
int verifyStartup(QApplication &app) {
    if (app.platformName()!="windows") return 2;
    QTemporaryDir temp;
    if (!temp.isValid()) return 3;
    app.setApplicationName(QFileInfo(temp.path()).fileName());
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    const QDir root(app.applicationDirPath());
    app.setLibraryPaths({root.path()});
    Editor editor;
    editor.setAttribute(Qt::WA_DontShowOnScreen);
    editor.show();
    app.processEvents();
    const auto *player=editor.findChild<QMediaPlayer *>();
    if (!player || !player->isAvailable() || !editor.findChild<Timeline *>() || editor.grab().isNull())
        return 4;
    for (const auto *name : {"ffmpeg.exe","ffprobe.exe"}) {
        QProcess tool;
        tool.start(root.filePath(name),{"-version"});
        if (!tool.waitForFinished(8000) || tool.exitStatus()!=QProcess::NormalExit || tool.exitCode()!=0)
            return 5;
    }
    return 0;
}

wchar_t diagnosticPath[32768]={};
LONG WINAPI recordException(EXCEPTION_POINTERS *exception) {
    if (exception && exception->ExceptionRecord && *diagnosticPath) {
        const auto file=CreateFileW(diagnosticPath,GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if (file!=INVALID_HANDLE_VALUE) {
            char line[160];
            DWORD bytes;
            auto size=wsprintfA(line,"LumaCut 2.1.0 Windows exception 0x%08lX, thread %lu\r\n",
                                exception->ExceptionRecord->ExceptionCode,GetCurrentThreadId());
            WriteFile(file,line,DWORD(size),&bytes,nullptr);
            CloseHandle(file);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
}
#endif
#include <QTimer>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("LumaCut");
    app.setOrganizationName("LumaCut");
    app.setApplicationVersion("2.1.0");
    app.setStyle("Fusion");
    app.setFont(QFont("Microsoft YaHei UI", 10));
    app.setWindowIcon(glyph(Symbol::Logo));
    app.setStyleSheet(styleSheet());
#ifdef Q_OS_WIN
    if (app.arguments().size()==2 && app.arguments().at(1)=="--verify-startup")
        return verifyStartup(app);
#endif
    installLogHandler();
#ifdef Q_OS_WIN
    const auto path=QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
        .filePath(QString("Logs/crash-%1-%2.txt").arg(GetCurrentProcessId()).arg(GetTickCount64()));
    if (path.size()<32767) {
        path.toWCharArray(diagnosticPath);
        SetUnhandledExceptionFilter(recordException);
    }
#endif
    QTranslator qt;
    const auto translations = QLibraryInfo::path(QLibraryInfo::TranslationsPath);
    if (qt.load("qt_zh_CN", translations) || qt.load("qtbase_zh_CN", translations))
        app.installTranslator(&qt);
    Editor editor;
    const auto available = editor.screen()->availableGeometry().size();
    if (editor.width() > available.width() || editor.height() + 40 > available.height())
        editor.showMaximized();
    else
        editor.show();
    if (app.arguments().size()>1) editor.openFiles(app.arguments().mid(1));
    else {
        editor.recover();
        QSettings settings;
        if (!settings.value("welcomeSeen",false).toBool()) {
            settings.setValue("welcomeSeen",true);
            QTimer::singleShot(0,&editor,[&editor]{editor.showGuide();});
        }
    }
    return app.exec();
}
