#pragma once

#include <QColor>
#include <QIcon>

class QPalette;

namespace P2GStyle {

// Workbench colours are scoped to the new surfaces. Dialogs and document renderers
// can continue to use the original EditorTheme palette.
struct Colors {
    QColor bg, rail, card, ink, muted, line, hot, wash, hover;
    QColor primary, onPrimary, primaryHover, primaryPressed, accentText, disabled, disabledInk;
};

const Colors &colors(const QPalette &palette);
QString styleSheet(const QPalette &palette);

enum class Icon {
    Brand, Home, PanelLeft, PanelRight, PanelBottom, Chat, Blueprint, Split,
    Library, Templates, Project, Plus, Folder, File, History, Settings, Save,
    Undo, Redo, Play, Sun, Moon, More, Review, ArrowUp, ArrowRight, ChevronDown,
    ChevronUp, Box, Count, Todo, Clock, Close, Check, Refresh, Back, Fit, ZoomIn,
    ZoomOut, Search, Trash, Terminal, Warning, Build, LayoutSave, Generate
};

enum class Tone { Normal, OnPrimary, Accent, Muted };

// Retain the icon on a button/action across theme and screen changes.
QIcon icon(Icon glyph, Tone tone = Tone::Normal);

} // namespace P2GStyle
