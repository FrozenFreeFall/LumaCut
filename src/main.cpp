#include "Editor.h"
#include "Style.h"
#include <QApplication>
#include <QLibraryInfo>
#include <QScreen>
#include <QTranslator>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("LumaCut");
    app.setOrganizationName("LumaCut");
    app.setStyle("Fusion");
    app.setFont(QFont("Microsoft YaHei UI", 10));
    app.setWindowIcon(glyph(Symbol::Logo));
    app.setStyleSheet(styleSheet());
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
    editor.openFiles(app.arguments().mid(1));
    return app.exec();
}
