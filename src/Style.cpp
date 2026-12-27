#include "Style.h"
#include <QPainter>
#include <QPainterPath>

QIcon glyph(Symbol symbol, QColor color) {
    QPixmap pm(96, 96);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(4, 4);
    p.setPen(QPen(color, 1.85, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    auto line = [&p](int x1, int y1, int x2, int y2){ p.drawLine(x1,y1,x2,y2); };
    auto triangle = [&] {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPolygon(QPolygonF{{6,3},{21,12},{6,21}});
    };
    switch (symbol) {
    case Symbol::Logo: {
        p.setPen(Qt::NoPen);
        QLinearGradient g(2, 0, 21, 24);
        g.setColorAt(0, QColor("#a2ffe1"));
        g.setColorAt(1, QColor("#27ceb1"));
        p.setBrush(g);
        p.drawRoundedRect(QRectF(0,0,24,24),6,6);
        p.setBrush(QColor("#112322"));
        p.drawPolygon(QPolygonF{{5,6},{10,6},{6,18},{3,18}});
        p.drawPolygon(QPolygonF{{13,5},{22,12},{9,19}});
        break;
    }
    case Symbol::Film:
        p.drawRoundedRect(2,4,20,16,2,2);
        line(7,4,7,20); line(17,4,17,20);
        for (int y : {9, 15}) { line(2,y,7,y); line(17,y,22,y); }
        break;
    case Symbol::Folder:
        p.drawPolygon(QPolygonF{{2,5},{9,5},{11,8},{22,8},{20,19},{3,19}});
        break;
    case Symbol::Save:
        p.drawPolygon(QPolygonF{{4,3},{16,3},{21,8},{21,21},{4,21}});
        p.drawRect(8,13,9,8); line(9,4,9,8); line(9,8,15,8);
        break;
    case Symbol::Import: case Symbol::Export:
        line(3,15,3,20); line(3,20,21,20); line(21,20,21,15);
        if (symbol == Symbol::Import) { p.translate(0,18); p.scale(1,-1); }
        line(12,3,12,15); line(7,8,12,3); line(17,8,12,3);
        break;
    case Symbol::Play: triangle(); break;
    case Symbol::Pause:
        p.fillRect(6,4,4,16,color); p.fillRect(15,4,4,16,color); break;
    case Symbol::Previous: case Symbol::Next:
        if (symbol == Symbol::Previous) { p.translate(24,0); p.scale(-1,1); }
        line(19,5,19,19); p.translate(0,3); p.scale(0.77,0.75); triangle(); break;
    case Symbol::Undo: case Symbol::Redo: {
        if (symbol == Symbol::Redo) { p.translate(24,0); p.scale(-1,1); }
        QPainterPath path;
        path.moveTo(3,10); path.cubicTo(15,4,21,10,21,18);
        p.drawPath(path); line(3,10,6,3); line(3,10,10,13); break;
    }
    case Symbol::Cut:
        p.drawEllipse(3,3,6,6); p.drawEllipse(3,15,6,6);
        line(8,8,20,20); line(8,16,20,4); break;
    case Symbol::Copy:
        p.drawRoundedRect(8,8,13,13,2,2); line(3,15,3,3); line(3,3,15,3); break;
    case Symbol::Delete:
        line(3,6,21,6); line(9,3,15,3); line(5,6,7,21); line(19,6,17,21);
        line(7,21,17,21); line(10,10,10,17); line(14,10,14,17); break;
    case Symbol::Fit:
        line(3,5,3,19); line(21,5,21,19); line(6,12,18,12);
        line(6,12,9,9); line(6,12,9,15); line(18,12,15,9); line(18,12,15,15); break;
    case Symbol::Plus: line(12,4,12,20); [[fallthrough]];
    case Symbol::Minus: line(4,12,20,12); break;
    }
    p.end();
    return QIcon(pm);
}

QString styleSheet() {
    return QStringLiteral(R"(
QWidget { color: #e4e7ef; font-size: 13px; }
QMainWindow, QWidget#base, QSplitter { background: #0e1015; }
QFrame#panel, QFrame#top { background: #1a1d24; border-radius: 8px; }
QFrame#top { background: #17191f; }
QLabel#heading { font-weight: 600; font-size: 14px; }
QLabel#brand { font-weight: 700; font-size: 19px; }
QLabel#muted, QPushButton:disabled, QDoubleSpinBox:disabled { color: #9199ab; }
QLabel#now { color: #62ebc6; font-family: Consolas; font-size: 14px; }
QLabel#total { color: #9da6ba; font-family: Consolas; font-size: 14px; }
QLabel#divider { background:#323640; }
QPushButton { background: #2a2e37; border: 0; border-radius: 5px; padding: 7px 12px; }
QPushButton:hover { background: #373d4b; }
QPushButton:checked { background: #24554e; color:#87ffe2; }
QPlainTextEdit, QSpinBox, QTabWidget::pane { background: #181c24; border:1px solid #353b48; padding:5px; }
QTabBar::tab { background:#282c35; padding:9px 15px; }
QTabBar::tab:selected {background:#29504b; color:#8af9df;}
QPushButton:pressed { background: #454c5b; }
QPushButton#flat { background: transparent; padding: 6px 9px; }
QPushButton#flat:hover { background: #303541; }
QPushButton#flat:disabled { background: transparent; }
QPushButton#accent { background: #62ebc6; color: #112421; font-weight: 600; padding: 8px 17px; }
QPushButton#accent:hover { background: #88f2d4; }
QPushButton#accent:disabled { background: #314740; color: #94b0a9; }
QPushButton#play { background: #62ebc6; border-radius: 17px; padding: 0; }
QPushButton#play:hover { background: #94f6d9; }
QMenu, QDialog, QMessageBox, QProgressDialog { background: #21242d; }
QMenu { border: 1px solid #363b47; padding: 5px; }
QMenu::item { padding: 7px 23px 7px 14px; border-radius: 3px; }
QMenu::item:selected { background: #383f4c; }
QMenu::separator { height: 1px; background: #3a3f48; margin: 4px; }
QLineEdit, QDoubleSpinBox, QComboBox { border: 1px solid #383e49; border-radius: 5px;
    background: #11141a; padding: 5px 7px; selection-background-color: #267563; }
QLineEdit:focus, QDoubleSpinBox:focus, QComboBox:focus { border-color: #51cead; }
QComboBox { background: #282c35; padding: 4px 7px; }
QComboBox QAbstractItemView { background:#292d35; selection-background-color:#31584e; }
QTableView, QTreeView, QTextBrowser { background:#161a22; alternate-background-color:#1d232c;
    gridline-color:#303744; selection-background-color:#25504a; selection-color:#dbfff8; border:1px solid #343b47; }
QHeaderView::section, QTableCornerButton::section { background:#292e38; border:0; color:#b9c4d7; padding:7px; }
QKeySequenceEdit { background:#171b23; color:#e4e7ef; }
QListWidget, QScrollArea { border: 0; background: transparent; outline: 0; }
QListWidget::item { background: #222630; border-radius: 6px; padding: 5px; margin: 2px 0; }
QListWidget::item:selected { background: #25463f; color: #cbfff1; }
QListWidget::item:hover:!selected { background: #2c313d; }
QSplitter::handle { background: #0e1015; }
QSlider::groove:horizontal { height: 4px; background: #444957; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #62ebc6; border-radius: 2px; }
QSlider::handle:horizontal { background: #e9edf4; width: 12px; margin: -4px 0; border-radius: 6px; }
QScrollBar { border:0; background:#17191f; height:11px; width:11px; }
QScrollBar::handle { background:#424852; border-radius:4px; min-width:20px; min-height:20px; }
QScrollBar::add-line, QScrollBar::sub-line { height:0; width:0; }
QScrollBar::add-page, QScrollBar::sub-page { background:none; }
QToolTip { background: #353946; color: white; padding: 4px; border: 1px solid #4c5262; }
QProgressBar { border:0; background:#12151b; text-align:center; }
QProgressBar::chunk { background:#267c69; }
)");
}
