#pragma once
#include <QColor>
#include <QFont>
#include <QIcon>
#include <functional>
class QApplication;
class QPainter;

namespace EditorTheme {
inline constexpr int SpaceSmall = 4;
inline constexpr int SpaceMedium = 8;
inline constexpr int SpaceLarge = 16;
inline constexpr int SpaceXLarge = 24;

enum class Icon {
    New, Open, Save, SaveAs, Undo, Redo, Delete, Check, Generate, Review, Build, Run, Stop,
    Export, Settings, Example, Search, Fit, Locate, Plus, Minus, Edit, History
};
QIcon icon(Icon glyph, bool onAccent = false);

// Shared painter for 24-unit line icons. The callback sets the pen at paint time,
// so a retained QIcon can respond to palette changes and fractional screen scales.
using GlyphPainter = std::function<void(QPainter *, QIcon::Mode, QIcon::State)>;
QIcon vectorIcon(GlyphPainter painter);
void drawGlyph(QPainter *painter, Icon glyph);

enum class Theme {
    Light,
    Dark,
};

struct Colors {
    QColor window, surface, surfaceAlt, text, textMuted, border;
    QColor accent, accentHover, accentPressed, onAccent, disabledText, disabledSurface;
    QColor canvas, gridMinor, gridMajor, nodeBody, nodeBorder, nodeHeader, nodeHeaderText;
    QColor nodeHover, nodeSelectedBody, portInput, portOutput, portCompatible, portCompatibleFill;
    QColor edge, selection, diffAdded, diffRemoved;
};

// Colours of the theme that is currently applied. Custom drawn items read them while painting,
// so switching themes does not have to push colours into item state.
const Colors &colors();
// Colours of a named theme. The light and dark sets are checked against each other by tests.
const Colors &colors(Theme theme);
Theme theme();
// Makes theme active and applies its palette, stylesheet and font to the whole application.
void setTheme(QApplication &application, Theme theme);
// Applies the active theme again. Reapplying it is stable, which isolated widget tests rely on.
void apply(QApplication &application);
QFont codeFont();
}
