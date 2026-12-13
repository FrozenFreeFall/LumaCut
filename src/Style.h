#pragma once
#include <QIcon>
#include <QString>

enum class Symbol {
    Logo, Folder, Save, Import, Export, Play, Pause, Previous, Next,
    Undo, Redo, Cut, Copy, Delete, Fit, Plus, Minus, Film
};

QIcon glyph(Symbol symbol, QColor color = QColor("#e4e7ef"));
QString styleSheet();
