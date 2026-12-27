#pragma once

#include <QApplication>
#include <QFontMetricsF>
#include <algorithm>

// Rows count from zero independently on the left and right sides of a card.
inline qreal expectedPortY(int row)
{
    const qreal textHeight = QFontMetricsF(QApplication::font()).height();
    const qreal pitch = std::max(32.0, textHeight + 10.0);
    const qreal first = std::max(94.0, pitch + 2 * textHeight + 10 + pitch / 2);
    return first + pitch * row;
}
