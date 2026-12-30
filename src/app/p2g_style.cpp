#include "app/p2g_style.h"
#include "ui/theme.h"

#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>

namespace P2GStyle {

const Colors &colors(const QPalette &palette)
{
    // Preserve the prototype's terracotta for artwork. Text, button and focus
    // colours have their own contrast against the different paper surfaces.
    static const Colors light{
        "#fdfcf9", "#f3f2ee", "#ffffff", "#292924", "#686861", "#e4e3dd",
        "#c75d37", "#faebe3", "#eae9e4",
        "#b64d29", "#ffffff", "#a74221", "#913819", "#9c3e1c", "#ecebe6", "#6a6964"
    };
    static const Colors dark{
        "#222320", "#1b1c1a", "#2b2c29", "#efede6", "#b4b3aa", "#41423d",
        "#e48961", "#4c3127", "#363733",
        "#e98d66", "#28170e", "#f29c76", "#dd8057", "#f4a685", "#3b3c37", "#b3b2ab"
    };
    return palette.color(QPalette::Window).lightness() < 128 ? dark : light;
}

namespace {

void drawIcon(QPainter *p, Icon glyph)
{
    using Legacy = EditorTheme::Icon;
    const auto line = [p](const QPolygonF &points) { p->drawPolyline(points); };
    const auto circle = [p](int x, int y, int r) { p->drawEllipse(QPoint(x, y), r, r); };
    switch (glyph) {
    case Icon::Plus: return EditorTheme::drawGlyph(p, Legacy::Plus);
    case Icon::Folder: return EditorTheme::drawGlyph(p, Legacy::Open);
    case Icon::History: return EditorTheme::drawGlyph(p, Legacy::History);
    case Icon::Settings: return EditorTheme::drawGlyph(p, Legacy::Settings);
    case Icon::Save: return EditorTheme::drawGlyph(p, Legacy::Save);
    case Icon::Undo: return EditorTheme::drawGlyph(p, Legacy::Undo);
    case Icon::Redo: return EditorTheme::drawGlyph(p, Legacy::Redo);
    case Icon::Play: return EditorTheme::drawGlyph(p, Legacy::Run);
    case Icon::Review: return EditorTheme::drawGlyph(p, Legacy::Review);
    case Icon::Check: return EditorTheme::drawGlyph(p, Legacy::Check);
    case Icon::Fit: return EditorTheme::drawGlyph(p, Legacy::Fit);
    case Icon::Search: return EditorTheme::drawGlyph(p, Legacy::Search);
    case Icon::Trash: return EditorTheme::drawGlyph(p, Legacy::Delete);
    case Icon::Build: return EditorTheme::drawGlyph(p, Legacy::Build);
    case Icon::Generate: return EditorTheme::drawGlyph(p, Legacy::Generate);
    case Icon::LayoutSave:
        line({{9,19},{3,19},{3,4},{20,4},{20,8},{3,8}});
        p->drawLine(9,8,9,19);
        p->drawLine(17,11,17,18);
        line({{13,14},{17,18},{21,14}});
        p->drawLine(13,21,21,21);
        break;
    case Icon::Brand:
        p->setBrush(p->pen().color());
        p->drawPolygon(QPolygonF{{2,7},{12,2},{22,7},{12,12}});
        line({{2,12},{12,17},{22,12}});
        line({{2,17},{12,22},{22,17}});
        break;
    case Icon::Home:
        line({{2,11},{12,3},{22,11}});
        line({{5,9},{5,21},{10,21},{10,15},{14,15},{14,21},{19,21},{19,9}});
        break;
    case Icon::PanelLeft:
    case Icon::PanelRight:
    case Icon::PanelBottom:
    case Icon::Split:
        p->drawRoundedRect(QRectF(2.5,4,19,16), 2.5, 2.5);
        if (glyph == Icon::PanelBottom) p->drawLine(3,14,21,14);
        else {
            const int x = glyph == Icon::Split ? 12 : glyph == Icon::PanelLeft ? 9 : 15;
            p->drawLine(x,4,x,20);
        }
        break;
    case Icon::Chat: {
        QPainterPath path;
        path.moveTo(7,4);
        path.lineTo(17,4); path.quadTo(21,4,21,8);
        path.lineTo(21,13); path.quadTo(21,17,17,17);
        path.lineTo(11,17); path.lineTo(5,21); path.lineTo(5,16);
        path.quadTo(3,15,3,13); path.lineTo(3,8); path.quadTo(3,4,7,4);
        p->drawPath(path);
        p->drawLine(8,9,16,9); p->drawLine(8,12,12,12);
        break;
    }
    case Icon::Blueprint:
        p->drawRoundedRect(QRectF(2.5,3.5,7,6), 1.5, 1.5);
        p->drawRoundedRect(QRectF(14.5,14.5,7,6), 1.5, 1.5);
        line({{10,6.5},{12,6.5},{12,17.5},{14,17.5}});
        break;
    case Icon::Library:
        p->drawRoundedRect(QRectF(3,4,5,16),1,1);
        p->drawLine(11,4,11,20);
        line({{14,6},{18,5},{22,19},{18,20},{14,6}});
        break;
    case Icon::Templates:
        for (int x : {3,14})
            for (int y : {3,14}) p->drawRoundedRect(QRect(x,y,7,7),1.5,1.5);
        break;
    case Icon::Project:
        line({{3,7},{3,5},{9,5},{11,7},{21,7},{21,19},{3,19},{3,7}});
        p->drawLine(3,10,21,10);
        break;
    case Icon::File:
        line({{5,2},{14,2},{19,7},{19,22},{5,22},{5,2}});
        line({{14,2},{14,7},{19,7}});
        p->drawLine(9,12,15,12); p->drawLine(9,16,14,16);
        break;
    case Icon::Sun:
        circle(12,12,4);
        p->translate(12,12);
        for (int i = 0; i < 8; ++i) { p->drawLine(0,7,0,10); p->rotate(45); }
        break;
    case Icon::Moon: {
        QPainterPath path;
        path.moveTo(21,14);
        path.cubicTo(17,25,3,22,3,12);
        path.cubicTo(3,8,6,4,10,3);
        path.cubicTo(7,10,14,17,21,14);
        p->drawPath(path);
        break;
    }
    case Icon::More:
        p->setBrush(p->pen().color()); p->setPen(Qt::NoPen);
        for (int x : {5,12,19}) p->drawEllipse(QPointF(x,12),1.6,1.6);
        break;
    case Icon::ArrowUp:
    case Icon::ArrowRight:
    case Icon::Back:
        p->translate(12,12);
        if (glyph != Icon::ArrowUp) p->rotate(glyph == Icon::Back ? -90 : 90);
        p->drawLine(0,-8,0,8);
        line({{-7,-1},{0,-8},{7,-1}});
        break;
    case Icon::ChevronDown: line({{6,9},{12,15},{18,9}}); break;
    case Icon::ChevronUp: line({{6,15},{12,9},{18,15}}); break;
    case Icon::Box:
        line({{3,7},{12,2},{21,7},{21,17},{12,22},{3,17},{3,7},{12,12},{21,7}});
        p->drawLine(12,12,12,22);
        break;
    case Icon::Count:
        p->drawLine(4,8,20,8); p->drawLine(4,16,20,16);
        p->drawLine(10,3,7,21); p->drawLine(17,3,14,21);
        break;
    case Icon::Todo:
        line({{3,6},{5,8},{9,4}}); line({{3,16},{5,18},{9,14}});
        p->drawLine(12,6,21,6); p->drawLine(12,16,21,16);
        break;
    case Icon::Clock:
        circle(12,12,9); line({{12,7},{12,12},{16,14}});
        break;
    case Icon::Close:
        p->drawLine(6,6,18,18); p->drawLine(6,18,18,6);
        break;
    case Icon::Refresh:
        p->drawArc(4,4,16,16,30*16,300*16); line({{20,3},{20,9},{14,9}});
        break;
    case Icon::ZoomIn:
    case Icon::ZoomOut:
        circle(10,10,7); p->drawLine(15,15,21,21); p->drawLine(7,10,13,10);
        if (glyph == Icon::ZoomIn) p->drawLine(10,7,10,13);
        break;
    case Icon::Terminal:
        p->drawRoundedRect(QRect(2,4,20,16),2,2);
        line({{6,9},{9,12},{6,15}}); p->drawLine(12,15,17,15);
        break;
    case Icon::Warning:
        line({{12,3},{22,20},{2,20},{12,3}});
        p->drawLine(12,9,12,13); p->drawPoint(12,16);
        break;
    }
}

} // namespace

QIcon icon(Icon glyph, Tone tone)
{
    return EditorTheme::vectorIcon([glyph, tone](QPainter *p, QIcon::Mode mode, QIcon::State state) {
        const auto palette = QApplication::palette();
        const auto &c = colors(palette);
        QColor ink = c.ink;
        if (mode == QIcon::Disabled) ink = c.disabledInk;
        else if (tone == Tone::OnPrimary) ink = c.onPrimary;
        else if (tone == Tone::Accent || glyph == Icon::Brand) ink = c.hot;
        else if (tone == Tone::Muted) ink = c.muted;
        else if (state == QIcon::On) ink = c.accentText;
        p->setPen(QPen(ink, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        drawIcon(p, glyph);
    });
}

QString styleSheet(const QPalette &palette)
{
    const auto &c = colors(palette);
    QString sheet = QStringLiteral(R"(
QMainWindow#p2gMainWindow, #p2gWorkbench, QFrame#welcomePanel, #p2gChat,
QDialog#blueprintSuggestionDialog {
    background: @bg; color: @ink; border: none;
}
QMainWindow#p2gMainWindow::separator {
    background: @line; height: 5px; width: 5px;
}
QMainWindow#p2gMainWindow::separator:hover { background: @hot; }
QMainWindow#p2gMainWindow QMenuBar {
    background: @bg; color: @ink; padding: 1px 4px; border-bottom: 1px solid @line;
}
QMainWindow#p2gMainWindow QMenuBar::item { border-radius: 5px; padding: 3px 7px; }
QMainWindow#p2gMainWindow QMenuBar::item:selected { background: @hover; color: @ink; }
QMainWindow#p2gMainWindow QMenuBar::item:pressed { background: @wash; color: @accent; }
QMainWindow#p2gMainWindow QMenu {
    background: @card; color: @ink; padding: 4px; border: 1px solid @line;
}
QMainWindow#p2gMainWindow QMenu::item:selected { background: @wash; color: @accent; }
QMainWindow#p2gMainWindow QMenu::item:disabled { color: @disabledInk; }
QMainWindow#p2gMainWindow QStatusBar {
    color: @muted; background: @rail; border-top: 1px solid @line;
}
QMainWindow#p2gMainWindow QStatusBar::item { border: none; }
QToolBar#blueprintToolbar {
    background: @bg; border-bottom: 1px solid @line; spacing: 3px; padding: 3px;
}
QToolBar#blueprintToolbar::separator { background: @line; }
QDockWidget#buildExportDock, QDockWidget#workspaceEditorDock, QDockWidget#generationProgressDock {
    background: @card; color: @ink;
}
QDockWidget#buildExportDock::title, QDockWidget#workspaceEditorDock::title,
QDockWidget#generationProgressDock::title {
    background: @rail; color: @ink; padding: 3px 8px;
}
#workbenchNavigation, #homeNavigation {
    background: @rail; color: @ink; border: none; border-right: 1px solid @line;
}
#workbenchHeader { background: @bg; border-bottom: 1px solid @line; }
#workbenchModes { background: @rail; border: 1px solid @line; border-radius: 9px; }
#workbenchBrand, #homeBrand { color: @ink; font-weight: 600; font-size: 19px; }
#workbenchProjectName { color: @ink; font-weight: 600; }
#p2gWorkbench QSplitter::handle, QSplitter#buildOutputSplitter::handle { background: @line; }
#p2gWorkbench QSplitter::handle:hover, QSplitter#buildOutputSplitter::handle:hover { background: @hot; }

QLabel[role="hero"] { color: @ink; font-size: 30px; font-weight: 600; }
QLabel[role="title"] { color: @ink; font-size: 16px; font-weight: 600; }
QLabel[role="section"] { color: @muted; font-size: 12px; font-weight: 600; }
QLabel[role="muted"], #welcomePanel QLabel[role="shortcut"] { color: @muted; font-size: 12px; }
QLabel[role="accent"] { color: @accent; font-weight: 600; }
QLabel[role="bubble"], QTextEdit[role="bubble"] {
    color: @ink; background: @rail; border: none; padding: 9px 12px; border-radius: 13px;
    selection-color: @onPrimary; selection-background-color: @primary;
}
#p2gChatMessage {
    color: @ink; background: transparent; border: none; padding: 0;
    selection-color: @onPrimary; selection-background-color: @primary;
}
QWidget[role="surface"] { background: @card; color: @ink; }
QWidget[role="card"], QWidget[role="composer"] {
    background: @card; color: @ink; border: 1px solid @line; border-radius: 12px;
}
QWidget[role="composer"] { border-radius: 17px; }
QWidget[role="composer"][focused="true"] { border-color: @hot; }
QPlainTextEdit[role="prompt"], QTextEdit[role="prompt"],
QPlainTextEdit[role="message"], QTextEdit[role="message"] {
    placeholder-text-color: @muted; color: @ink; background: transparent; border: none; padding: 0;
    selection-color: @onPrimary; selection-background-color: @primary;
}
QPlainTextEdit[role="prompt"], QTextEdit[role="prompt"] { font-size: 16px; }
QPlainTextEdit[role="message"], QTextEdit[role="message"] { font-size: 14px; }
QScrollArea[role="clear"], QScrollArea[role="clear"] > QWidget,
QScrollArea[role="clear"] > QWidget > QWidget {
    background: transparent; border: none;
}

QAbstractButton[role="navigation"], QAbstractButton[role="new"], QAbstractButton[role="mode"],
QAbstractButton[role="tool"], QAbstractButton[role="outline"], QAbstractButton[role="chip"],
QComboBox[role="tool"], QToolBar#blueprintToolbar QToolButton[role="quiet"] {
    color: @ink; background: transparent; border: 1px solid transparent;
    border-radius: 7px; padding: 3px 5px;
}
QAbstractButton[role="navigation"], QAbstractButton[role="new"] {
    text-align: left; padding: 6px 10px; border-radius: 8px;
}
QAbstractButton[role="new"] { background: @card; border-color: @line; }
QAbstractButton[role="mode"] { padding: 3px 7px; border-radius: 6px; }
QAbstractButton[role="outline"], QAbstractButton[role="chip"] {
    border-color: @line; border-radius: 8px; padding: 5px 11px;
}
QAbstractButton[role="chip"] { border-radius: 15px; }
QToolButton#workbenchMore::menu-indicator, QToolButton#v2MoreCanvasTools::menu-indicator {
    image: none; width: 0; height: 0;
}
QPushButton#welcomeRecentProjects { color: @muted; font-size: 12px; font-weight: 600; }
QPushButton#welcomeRecentProjects::menu-indicator {
    subcontrol-origin: padding; subcontrol-position: center right; right: 9px;
}
QComboBox[role="tool"] QAbstractItemView {
    background: @card; color: @ink; border: 1px solid @line;
    selection-background-color: @wash; selection-color: @accent;
}
QAbstractButton[role="navigation"]:hover:enabled, QAbstractButton[role="new"]:hover:enabled,
QAbstractButton[role="mode"]:hover:enabled, QAbstractButton[role="tool"]:hover:enabled,
QAbstractButton[role="outline"]:hover:enabled, QAbstractButton[role="chip"]:hover:enabled,
QComboBox[role="tool"]:hover:enabled, QToolBar#blueprintToolbar QToolButton[role="quiet"]:hover {
    color: @ink; background: @hover;
}
QAbstractButton[role="mode"]:checked:enabled {
    background: @card; color: @accent; border-color: @line;
}
QAbstractButton[role="tool"]:checked, QAbstractButton[role="navigation"]:checked,
QAbstractButton[role="navigation"]:pressed, QAbstractButton[role="new"]:pressed,
QAbstractButton[role="mode"]:pressed, QAbstractButton[role="tool"]:pressed,
QAbstractButton[role="outline"]:pressed, QAbstractButton[role="chip"]:pressed,
QToolBar#blueprintToolbar QToolButton[role="quiet"]:checked {
    background: @wash; color: @accent;
}
QAbstractButton[role="navigation"]:focus, QAbstractButton[role="new"]:focus,
QAbstractButton[role="mode"]:focus, QAbstractButton[role="tool"]:focus,
QAbstractButton[role="outline"]:focus, QAbstractButton[role="chip"]:focus,
QComboBox[role="tool"]:focus, QToolBar#blueprintToolbar QToolButton[role="quiet"]:focus {
    border-color: @hot;
}
QAbstractButton[role="navigation"]:disabled, QAbstractButton[role="new"]:disabled,
QAbstractButton[role="mode"]:disabled, QAbstractButton[role="tool"]:disabled,
QAbstractButton[role="outline"]:disabled, QAbstractButton[role="chip"]:disabled,
QComboBox[role="tool"]:disabled, QToolBar#blueprintToolbar QToolButton[role="quiet"]:disabled {
    background: transparent; color: @disabledInk;
}
)");

    sheet += QStringLiteral(R"(
#p2gWorkbench #v2NodeLibraryTree, #p2gWorkbench #v2Properties, #p2gWorkbench #v2Diagnostics {
    background: @bg; color: @ink; border: none;
    selection-background-color: @wash; selection-color: @accent;
}
#p2gWorkbench #v2NodeLibraryTree::item { padding: 4px 2px; border-radius: 5px; }
#p2gWorkbench #v2NodeLibraryTree::item:hover:!selected { background: @hover; }
#p2gWorkbench #v2NodeLibraryTree::item:selected { background: @wash; color: @accent; }
#p2gWorkbench #v2GraphicsView, #suggestionCanvas { border: none; }
/* Leave the native check mark intact. The empty box needs its own outline on paper. */
#p2gWorkbench #v2GridSnapCheckBox, #p2gWorkbench #v2DeveloperInfo { color: @ink; }
#p2gWorkbench #v2GridSnapCheckBox::indicator:unchecked,
#p2gWorkbench #v2DeveloperInfo::indicator:unchecked {
    background: @card; border: 1px solid @muted; border-radius: 3px;
}
#p2gWorkbench #v2GridSnapCheckBox::indicator:unchecked:hover,
#p2gWorkbench #v2DeveloperInfo::indicator:unchecked:hover {
    background: @wash; border-color: @hot;
}
#p2gWorkbench #v2GridSnapCheckBox:disabled,
#p2gWorkbench #v2DeveloperInfo:disabled { color: @disabledInk; }
#p2gWorkbench #v2GridSnapCheckBox::indicator:unchecked:disabled,
#p2gWorkbench #v2DeveloperInfo::indicator:unchecked:disabled {
    background: @disabled; border-color: @thumb;
}

/* QScrollArea also fills the installed content widget with its window colour. */
#buildFormScrollArea, #buildFormScrollArea > .QWidget, #buildFormScrollArea > QWidget > .QWidget,
#p2gGenerationScroll, #p2gGenerationScroll > .QWidget, #p2gGenerationScroll > QWidget > .QWidget {
    background: @card; color: @ink; border: none;
}
#buildFormScrollArea QLabel, #p2gGenerationGuidance { color: @ink; }
#p2gWorkbench #v2FindNodeEdit, #p2gWorkbench #v2NodeLibraryCategoryCombo,
#p2gWorkbench #v2NodeLibrarySearchEdit, #blueprintSuggestionDialog QComboBox,
#buildExportDock QLineEdit, #buildExportDock QComboBox {
    background: @card; color: @ink; border: 1px solid @line; border-radius: 6px;
    selection-background-color: @wash; selection-color: @accent;
}
#p2gWorkbench #v2FindNodeEdit:focus, #p2gWorkbench #v2NodeLibraryCategoryCombo:focus,
#p2gWorkbench #v2NodeLibrarySearchEdit:focus, #blueprintSuggestionDialog QComboBox:focus,
#buildExportDock QLineEdit:focus, #buildExportDock QComboBox:focus { border-color: @hot; }
#buildExportDock QLineEdit:disabled, #buildExportDock QComboBox:disabled,
#blueprintSuggestionDialog QComboBox:disabled { background: @disabled; color: @disabledInk; }
#buildExportDock QPushButton, #buildFormScrollArea QToolButton, #runProjectButton, #blueprintSuggestionDialog QPushButton {
    background: @card; color: @ink; border: 1px solid @line; border-radius: 6px;
    padding: 4px 8px;
}
#buildExportDock QPushButton:hover, #buildFormScrollArea QToolButton:hover,
#runProjectButton:hover, #blueprintSuggestionDialog QPushButton:hover { background: @hover; }
#buildFormScrollArea QToolButton:pressed, #runProjectButton:pressed { background: @wash; }
#buildExportDock QPushButton:focus, #buildFormScrollArea QToolButton:focus,
#runProjectButton:focus, #blueprintSuggestionDialog QPushButton:focus { border-color: @hot; }
#buildExportDock QPushButton:disabled, #buildFormScrollArea QToolButton:disabled,
#runProjectButton:disabled, #blueprintSuggestionDialog QPushButton:disabled {
    background: @disabled; color: @disabledInk;
}
#p2gProblemsLog, #p2gGenerationLog, #p2gRunLog, #buildLog {
    placeholder-text-color: @muted;
    background: @card; color: @ink; border: none;
    selection-background-color: @wash; selection-color: @accent;
}
#p2gOutputBar { background: @card; border-bottom: 1px solid @line; }
#p2gWorkbench #reviewViewTabs::pane, #suggestionTabs::pane {
    background: @card; border: 1px solid @line; border-radius: 7px;
}
#p2gWorkbench #reviewViewTabs QTabBar::tab, #p2gOutputTabs::tab, #suggestionTabs QTabBar::tab {
    background: transparent; color: @muted; padding: 5px 10px;
    border: none; border-bottom: 2px solid transparent;
}
#p2gWorkbench #reviewViewTabs QTabBar::tab:hover, #p2gOutputTabs::tab:hover,
#suggestionTabs QTabBar::tab:hover { background: @hover; color: @ink; }
#p2gWorkbench #reviewViewTabs QTabBar::tab:selected, #p2gOutputTabs::tab:selected,
#suggestionTabs QTabBar::tab:selected {
    border-bottom-color: @hot; color: @accent;
}
#p2gWorkbench #candidateFiles, #p2gWorkbench #reviewCommentsList, #p2gWorkbench #commentTextEdit,
#suggestionPrompt, #suggestionChanges, #suggestionDetails {
    background: @card; color: @ink; border: 1px solid @line; border-radius: 8px;
    selection-background-color: @wash; selection-color: @accent;
}
#suggestionPrompt { padding: 6px; placeholder-text-color: @muted; }
#suggestionChanges { alternate-background-color: @rail; }
#p2gWorkbench #candidateFiles:focus, #p2gWorkbench #reviewCommentsList:focus,
#p2gWorkbench #commentTextEdit:focus,
#suggestionPrompt:focus, #suggestionChanges:focus, #suggestionDetails:focus { border-color: @hot; }
#p2gWorkbench #candidateFiles::item, #p2gWorkbench #reviewCommentsList::item {
    padding: 4px 5px; border-radius: 5px;
}
#p2gWorkbench #candidateFiles::item:selected, #p2gWorkbench #reviewCommentsList::item:selected {
    color: @accent; background: @wash;
}
#suggestionChanges QHeaderView::section {
    background: @rail; color: @muted; border: none; border-bottom: 1px solid @line;
}
)");

    // Legacy dialogs share the "primary" role. Restrict the workbench overrides
    // to these surfaces, including the standalone welcome and suggestion views.
    for (const auto *root : {"welcomePanel", "p2gWorkbench", "p2gChat", "blueprintSuggestionDialog",
                             "buildExportDock", "blueprintToolbar"}) {
        sheet += QStringLiteral(R"(
#%1 QAbstractButton[role="primary"] {
    background: @primary; color: @onPrimary; border: 1px solid @primary;
    border-radius: 8px; padding: 4px 10px; font-weight: 600;
}
#%1 QAbstractButton[role="primary"]:hover:enabled { background: @over; border-color: @over; }
#%1 QAbstractButton[role="primary"]:pressed:enabled { background: @pressed; border-color: @pressed; }
#%1 QAbstractButton[role="primary"]:focus { border-color: @ink; }
#%1 QAbstractButton[role="primary"]:disabled {
    color: @disabledInk; border-color: @disabled; background: @disabled;
}
)").arg(QString::fromLatin1(root));
    }
    for (const auto *root : {"p2gWorkbench", "buildExportDock", "blueprintSuggestionDialog", "welcomePanel"}) {
        sheet += QStringLiteral(R"(
#%1 QScrollBar { background: @rail; border: none; margin: 0; }
#%1 QScrollBar:vertical { width: 12px; }
#%1 QScrollBar:horizontal { height: 12px; }
#%1 QScrollBar::handle { background: @thumb; border-radius: 3px; margin: 3px; }
#%1 QScrollBar::handle:vertical { min-height: 24px; }
#%1 QScrollBar::handle:horizontal { min-width: 24px; }
#%1 QScrollBar::handle:hover { background: @muted; }
#%1 QScrollBar::handle:pressed { background: @hot; }
#%1 QScrollBar::add-line, #%1 QScrollBar::sub-line { width: 0; height: 0; border: none; }
#%1 QScrollBar::add-page, #%1 QScrollBar::sub-page { background: transparent; }
#%1 QAbstractScrollArea::corner { background: @rail; }
)").arg(QString::fromLatin1(root));
    }
    sheet += QStringLiteral(R"(
#welcomePanel QPushButton#homePreview { padding: 0; border-radius: 12px; }
#p2gChat QPushButton#p2gChatSend {
    min-width: 29px; min-height: 29px; padding: 0; border-radius: 10px;
}
)");

    return sheet.replace("@bg", c.bg.name()).replace("@rail", c.rail.name())
        .replace("@card", c.card.name()).replace("@ink", c.ink.name())
        .replace("@muted", c.muted.name()).replace("@line", c.line.name())
        .replace("@hot", c.hot.name()).replace("@wash", c.wash.name())
        .replace("@hover", c.hover.name()).replace("@accent", c.accentText.name())
        .replace("@primary", c.primary.name()).replace("@onPrimary", c.onPrimary.name())
        .replace("@over", c.primaryHover.name()).replace("@pressed", c.primaryPressed.name())
        .replace("@thumb", c.bg.lightness() < 128 ? "#77786f" : "#88877f")
        .replace("@disabledInk", c.disabledInk.name()).replace("@disabled", c.disabled.name());
}

} // namespace P2GStyle
