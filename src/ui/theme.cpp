#include "ui/theme.h"
#include <QApplication>
#include <QFontDatabase>
#include <QIconEngine>
#include <QPainter>
#include <QPalette>
#include <QStyleFactory>

namespace {

// Both sets are written in Colors order: window, surface, surfaceAlt, text, textMuted, border,
// accent, accentHover, accentPressed, onAccent, disabledText, disabledSurface, canvas, gridMinor,
// gridMajor, nodeBody, nodeBorder, nodeHeader, nodeHeaderText, nodeHover, nodeSelectedBody,
// portInput, portOutput, portCompatible, portCompatibleFill, edge, selection, diffAdded,
// diffRemoved. Light keeps the original visual language; dark mirrors it on a dark surface.
const EditorTheme::Colors LightColors{
    "#f1f5f9", "#ffffff", "#e8eef6", "#14233b", "#475569", "#bac7d8",
    "#1d4ed8", "#1e40af", "#1e3a8a", "#ffffff", "#475569", "#e2e8f0",
    "#f8fafc", "#e2e8f0", "#cbd5e1", "#ffffff", "#64748b", "#dbeafe", "#1e3a8a",
    "#2563eb", "#eff6ff", "#0369a1", "#6d28d9", "#166534", "#dcfce7",
    "#159464", "#1d4ed8", "#dcfce7", "#fee2e2"
};

// The node header pair and the port colours swap their roles: the dark theme paints the light
// theme's dark accents on dark surfaces so the same element hierarchy stays readable.
const EditorTheme::Colors DarkColors{
    "#0f172a", "#1e293b", "#2b3a50", "#ecf2fa", "#a8b8ce", "#50617b",
    "#2563eb", "#245bd0", "#1d4ed8", "#ffffff", "#cbd5e1", "#334155",
    "#0b1220", "#1e293b", "#334155", "#1e293b", "#94a3b8", "#1e3a8a", "#dbeafe",
    "#60a5fa", "#172554", "#38bdf8", "#a78bfa", "#4ade80", "#052e16",
    "#49cf99", "#60a5fa", "#14532d", "#7f1d1d"
};

EditorTheme::Theme ActiveTheme = EditorTheme::Theme::Light;

// Qt requests both raster pixmaps (tool buttons) and direct painting (menus).
// Keep the geometry in logical units and resolve the palette at paint time.
class GlyphEngine final : public QIconEngine {
public:
    GlyphEngine(EditorTheme::Icon glyph, bool onAccent) : glyph(glyph), onAccent(onAccent) {}
    QIconEngine *clone() const override { return new GlyphEngine(glyph, onAccent); }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap result(size);
        result.fill(Qt::transparent);
        QPainter painter(&result);
        paint(&painter, result.rect(), mode, state);
        return result;
    }

    void paint(QPainter *p, const QRect &rect, QIcon::Mode mode, QIcon::State) override {
        using EditorTheme::Icon;
        const auto &c = EditorTheme::colors();
        const QColor ink = mode == QIcon::Disabled ? c.disabledText :
            (onAccent || mode == QIcon::Selected) ? c.onAccent : c.text;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const auto scale = qMin(rect.width(), rect.height()) / 24.0;
        p->translate(QRectF(rect).center());
        p->scale(scale, scale);
        p->translate(-12, -12);
        p->setBrush(Qt::NoBrush);
        p->setPen(QPen(ink, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const auto line = [p](const QPolygonF &points) { p->drawPolyline(points); };
        switch (glyph) {
        case Icon::New:
            line({{14,3},{5,3},{5,21},{19,21},{19,8},{14,3},{14,8},{19,8}});
            p->drawLine(9,14,15,14); p->drawLine(12,11,12,17); break;
        case Icon::Open:
            line({{3,19},{3,5},{9,5},{11,7},{20,7},{20,10}});
            line({{3,19},{6,10},{22,10},{19,19},{3,19}}); break;
        case Icon::Save:
        case Icon::SaveAs:
            line({{11,20},{4,20},{4,4},{16,4},{20,8},{20,11}});
            line({{8,4},{8,10},{15,10},{15,4}});
            if (glyph == Icon::Save) {
                line({{11,20},{20,20},{20,11}});
                line({{8,20},{8,14},{16,14},{16,20}});
            } else line({{13,21},{14,17},{19,12},{22,15},{17,20},{13,21}});
            break;
        case Icon::Undo:
        case Icon::Redo:
            if (glyph == Icon::Redo) { p->translate(24,0); p->scale(-1,1); }
            line({{9,5},{4,10},{9,15}});
            p->drawLine(4,10,15,10); p->drawArc(10,10,10,10,-90*16,180*16);
            p->drawLine(15,20,9,20); break;
        case Icon::Delete:
            line({{5,6},{6,21},{18,21},{19,6}});
            p->drawLine(3,6,21,6); p->drawLine(9,3,15,3);
            p->drawLine(10,10,10,17); p->drawLine(14,10,14,17); break;
        case Icon::Check: line({{4,12},{10,18},{20,6}}); break;
        case Icon::Generate:
            line({{8,7},{3,12},{8,17}}); line({{16,7},{21,12},{16,17}});
            p->drawLine(14,4,10,20); break;
        case Icon::Review:
            line({{3,4},{21,4},{21,17},{11,17},{6,21},{6,17},{3,17},{3,4}});
            line({{8,10},{11,13},{16,8}}); break;
        case Icon::Build:
            line({{13,4},{17,3},{14,7},{17,10},{21,7},{20,12},{17,14},{13,14},
                  {6,21},{3,18},{10,11},{10,7},{13,4}}); break;
        case Icon::Run: line({{6,4},{20,12},{6,20},{6,4}}); break;
        case Icon::Stop: p->drawRoundedRect(QRectF(5,5,14,14),2,2); break;
        case Icon::Export:
            line({{4,14},{4,20},{20,20},{20,14}}); p->drawLine(12,15,12,3);
            line({{7,8},{12,3},{17,8}}); break;
        case Icon::Settings:
            for (int y : {7,17}) {
                const int x = y == 7 ? 8 : 16;
                p->drawLine(2,y,x-3,y); p->drawLine(x+3,y,22,y);
                p->drawEllipse(QPoint(x,y),3,3);
            }
            break;
        case Icon::Example:
            p->drawRect(2,4,7,6); p->drawRect(15,14,7,6);
            line({{9,7},{12,7},{12,17},{15,17}}); break;
        case Icon::Search:
            p->drawEllipse(QPoint(10,10),7,7); p->drawLine(15,15,21,21); break;
        case Icon::Fit:
            for (int i = 0; i < 4; ++i) {
                line({{3,9},{3,3},{9,3}}); p->translate(24,0); p->rotate(90);
            }
            break;
        case Icon::Locate:
            p->drawEllipse(QPoint(12,12),7,7); p->drawEllipse(QPoint(12,12),2,2);
            for (int i = 0; i < 4; ++i) {
                p->drawLine(12,2,12,5); p->translate(24,0); p->rotate(90);
            }
            break;
        case Icon::Plus: p->drawLine(12,4,12,20); [[fallthrough]];
        case Icon::Minus: p->drawLine(4,12,20,12); break;
        case Icon::Edit:
            line({{3,21},{4,16},{17,3},{21,7},{8,20},{3,21}});
            p->drawLine(14,6,18,10); break;
        case Icon::History:
            p->drawArc(4,4,16,16,180*16,325*16);
            line({{2,7},{4,12},{9,10}}); line({{12,7},{12,12},{16,14}}); break;
        }
        p->restore();
    }
private:
    EditorTheme::Icon glyph;
    bool onAccent;
};

} // namespace

namespace EditorTheme {
QIcon icon(Icon glyph, bool onAccent)
{
    return QIcon(new GlyphEngine(glyph, onAccent));
}
const Colors &colors()
{
    return colors(ActiveTheme);
}

const Colors &colors(Theme theme)
{
    return theme == Theme::Dark ? DarkColors : LightColors;
}

Theme theme()
{
    return ActiveTheme;
}

void setTheme(QApplication &application, Theme theme)
{
    ActiveTheme = theme;
    apply(application);
}

QFont codeFont() { return QFontDatabase::systemFont(QFontDatabase::FixedFont); }

void apply(QApplication &application)
{
    // Reapplication is deliberately stable (also useful for isolated widget tests).
    application.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QFont font = application.font();
    if (font.pointSizeF() > 0 && font.pointSizeF() < 10)
        font.setPointSizeF(10);
    application.setFont(font);
    const auto &c = colors();
    QPalette palette;
    palette.setColor(QPalette::Window, c.window);
    palette.setColor(QPalette::WindowText, c.text);
    palette.setColor(QPalette::Base, c.surface);
    palette.setColor(QPalette::AlternateBase, c.window);
    palette.setColor(QPalette::Text, c.text);
    palette.setColor(QPalette::Button, c.surface);
    palette.setColor(QPalette::ButtonText, c.text);
    palette.setColor(QPalette::Highlight, c.accent);
    palette.setColor(QPalette::HighlightedText, c.onAccent);
    palette.setColor(QPalette::ToolTipBase, c.surface);
    palette.setColor(QPalette::ToolTipText, c.text);
    palette.setColor(QPalette::PlaceholderText, c.textMuted);
    palette.setColor(QPalette::Link, c.selection);
    for (auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText})
        palette.setColor(QPalette::Disabled, role, c.disabledText);
    palette.setColor(QPalette::Disabled, QPalette::Button, c.disabledSurface);
    application.setPalette(palette);
    QString style = QStringLiteral(R"(
QToolBar { background: %1; border: 0; border-bottom: 1px solid %2; spacing: 4px; padding: 4px; }
QToolBar::separator { background: %2; width: 1px; margin: 5px 4px; }
QToolBar QToolButton[role="quiet"] { border-color: transparent; background: transparent; }
QToolBar QToolButton[role="quiet"]:hover { background: %3; }
QToolBar QToolButton[role="quiet"]:focus { border-color: %13; }
QToolBar QToolButton[role="quiet"]:pressed, QToolBar QToolButton[role="quiet"]:checked { background: %6; }
QDockWidget::title { background: %3; color: %4; padding: 4px 8px; font-weight: bold; }
QFrame#welcomePanel { background: %1; border: 1px solid %2; border-radius: 12px; }
#welcomePanel QPushButton { min-height: 26px; border-radius: 6px; }
#welcomePanel QLabel#welcomeDropHint, #welcomePanel QLabel[role="shortcut"], QLabel#welcomeHint,
QLabel[role="hint"] { color: %12; }
QLabel#welcomeDropHint { border: 1px dashed %2; border-radius: 6px; padding: 8px; }
QLabel#v2ProjectLocation { background: %3; padding: 6px 8px; border-radius: 6px; }
QLabel#v2ProjectLocation[invalid="true"] { background: %15; color: %14; }
QLabel[role="error"], QPushButton[role="danger"]:enabled { color: %14; }
QPushButton[role="danger"]:hover:enabled { border-color: %14; background: %15; }
QLabel[role="success"] { color: %16; }
QPushButton, QToolButton { background: %1; color: %4; border: 1px solid %2; border-radius: 4px; padding: 4px 8px; }
QPushButton:hover, QToolButton:hover { background: %3; border-color: %5; }
QPushButton:pressed, QToolButton:pressed, QToolButton:checked { background: %6; }
QPushButton:focus, QToolButton:focus { border: 2px solid %13; padding: 3px 7px; }
QPushButton[role="primary"], QToolButton[role="primary"] { background: %5; color: %7; border-color: %5; }
QPushButton[role="primary"]:hover, QToolButton[role="primary"]:hover { background: %8; }
QPushButton[role="primary"]:pressed, QToolButton[role="primary"]:pressed { background: %9; }
QPushButton[role="primary"]:focus, QToolButton[role="primary"]:focus { border-color: %4; }
QPushButton:disabled, QToolButton:disabled, QPushButton[role="primary"]:disabled, QToolButton[role="primary"]:disabled { background: %11; color: %10; border-color: %2; }
QLineEdit, QComboBox, QPlainTextEdit, QTextEdit, QAbstractItemView { background: %1; color: %4; border: 1px solid %2; border-radius: 3px; selection-background-color: %5; selection-color: %7; }
QLineEdit, QComboBox { padding: 4px; }
QLineEdit:focus, QComboBox:focus, QPlainTextEdit:focus, QTextEdit:focus, QAbstractItemView:focus { border-color: %13; }
QListWidget::item:hover:!selected, QTreeWidget::item:hover:!selected { background: %3; }
QSplitter::handle { background: %3; }
QSplitter::handle:hover { background: %13; }
QLineEdit:disabled, QComboBox:disabled { background: %11; color: %10; }
QHeaderView::section { background: %3; color: %4; border: 0; border-right: 1px solid %2; border-bottom: 1px solid %2; padding: 4px; }
QGroupBox { border: 1px solid %2; border-radius: 4px; margin-top: 10px; padding-top: 8px; }
QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0 4px; color: %4; }
QMenu { background: %1; color: %4; border: 1px solid %2; }
QMenuBar { background: %1; color: %4; padding: 4px; }
QMenuBar::item:selected { background: %3; }
QMenuBar::item:pressed { background: %5; color: %7; }
QMenuBar::item:disabled { color: %10; }
QMenu::item:selected { background: %5; color: %7; }
QMenu::item:disabled { color: %10; }
QStatusBar { background: %3; color: %4; }
)");
    const QList<QColor> tokens{c.surface,c.border,c.surfaceAlt,c.text,c.accent,c.nodeHeader,
                              c.onAccent,c.accentHover,c.accentPressed,c.disabledText,
                              c.disabledSurface,c.textMuted,c.selection,
                              QColor(theme() == Theme::Dark ? "#fecaca" : "#991b1b"),
                              c.diffRemoved,c.portCompatible};
    for (int i = tokens.size(); i > 0; --i)
        style.replace(QStringLiteral("%") + QString::number(i), tokens[i - 1].name());
    application.setStyleSheet(style);
}
}
