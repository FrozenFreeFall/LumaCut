#pragma once

#include "Types.h"

#include <QFont>
#include <QFontMetricsF>
#include <QStringList>
#include <QTextBoundaryFinder>

inline QFont captionFont(const Clip &clip, QSize size)
{
    const double unit = qMin(size.width(), size.height()) / 1080.;
    QFont font(clip.font);
    font.setPixelSize(qMax(4, qRound(unit * (clip.fontSize ? clip.fontSize : 53))));
    font.setWeight(QFont::DemiBold);
    return font;
}

// Use grapheme boundaries for both wrapping and highlighting so a surrogate
// pair or a combining mark stays with the rest of the visible character.
inline QStringList captionLines(const QString &text, const QFontMetricsF &fm, int width)
{
    QStringList lines;
    for (const auto &paragraph : text.split('\n')) {
        QTextBoundaryFinder chars(QTextBoundaryFinder::Grapheme, paragraph);
        QString line;
        qsizetype first = 0;
        for (auto end = chars.toNextBoundary(); end >= 0; end = chars.toNextBoundary()) {
            const auto glyph = paragraph.mid(first, end - first);
            if (!line.isEmpty() && fm.horizontalAdvance(line + glyph) > width * .88) {
                lines << line;
                line.clear();
            }
            line += glyph;
            first = end;
        }
        lines << line;
    }
    return lines;
}
