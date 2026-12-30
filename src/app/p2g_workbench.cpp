#include "app/p2g_workbench.h"

#include "app/p2g_style.h"

#include <QAction>
#include <QButtonGroup>
#include <QDir>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QScrollArea>
#include <QSettings>
#include <QSplitter>
#include <QStackedLayout>
#include <QToolButton>
#include <QVBoxLayout>
#include <utility>

namespace {
using P2GStyle::Icon;
using P2GStyle::icon;

constexpr auto ModeKey = "ui/workbench/mode";
constexpr auto NavigationKey = "ui/workbench/navigation";
constexpr auto PropertiesKey = "ui/workbench/properties";
constexpr auto ChatSizeKey = "ui/workbench/chatPercent";
constexpr auto PropertiesSizeKey = "ui/workbench/propertiesPercent";

QToolButton *button(QWidget *parent, const char *name, const char *role, QAction *action = nullptr)
{
    auto *result = new QToolButton(parent);
    result->setObjectName(name);
    result->setProperty("role", role);
    result->setIconSize(QSize(18, 18));
    result->setCursor(Qt::PointingHandCursor);
    result->setFocusPolicy(Qt::StrongFocus);
    result->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    if (action) {
        result->setDefaultAction(action);
        QObject::connect(action, &QAction::visibleChanged, result,
                         [result, action] { result->setVisible(action->isVisible()); });
    }
    return result;
}

void describe(QToolButton *tool, const QString &text)
{
    tool->setText(text);
    tool->setToolTip(text);
    tool->setAccessibleName(text);
}

int percent(const QSplitter *splitter, int index)
{
    const auto sizes = splitter->sizes();
    return qRound(100.0 * sizes.at(index) / qMax(1, sizes.first() + sizes.last()));
}
} // namespace

P2GWorkbench::P2GWorkbench(QWidget *canvas, QWidget *chat, QWidget *properties, QWidget *parent)
    : QWidget(parent), m_canvas(canvas), m_chat(chat), m_properties(properties)
{
    setObjectName("p2gWorkbench");
    setAttribute(Qt::WA_StyledBackground);
    QSettings settings;
    bool valid = false;
    const int mode = settings.value(ModeKey).toInt(&valid);
    if (valid && mode >= int(Mode::Chat) && mode <= int(Mode::Split)) m_mode = Mode(mode);
    m_navigationEnabled = settings.value(NavigationKey, true).toBool();
    m_propertiesEnabled = settings.value(PropertiesKey, true).toBool();
    m_chatPercent = qBound(22, settings.value(ChatSizeKey, 34).toInt(), 70);
    m_propertiesPercent = qBound(16, settings.value(PropertiesSizeKey, 25).toInt(), 48);

    const auto command = [this](Icon glyph) { return new QAction(icon(glyph), {}, this); };
    m_commands = {command(Icon::Plus), command(Icon::Folder), command(Icon::History),
                  command(Icon::Settings), command(Icon::Play), command(Icon::Save),
                  command(Icon::Home), command(Icon::PanelBottom)};
    m_commands.run->setIcon(icon(Icon::Play, P2GStyle::Tone::OnPrimary));
    m_library = command(Icon::Library);
    m_templates = command(Icon::Templates);
    connect(m_library, &QAction::triggered, this, [this] {
        if (m_mode == Mode::Chat) setMode(Mode::Blueprint);
        emit nodeLibraryRequested();
    });
    connect(m_templates, &QAction::triggered, this, [this] {
        if (m_mode == Mode::Chat) setMode(Mode::Blueprint);
        emit templatesRequested();
    });

    m_pages = new QStackedLayout(this);
    m_pages->setContentsMargins(0, 0, 0, 0);
    m_workspace = new QWidget(this);
    m_pages->addWidget(m_workspace);
    auto *root = new QVBoxLayout(m_workspace);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    auto *body = new QHBoxLayout;
    body->setSpacing(0);
    root->addLayout(body, 1);
    createNavigation();
    body->addWidget(m_navigation);
    auto *main = new QVBoxLayout;
    main->setSpacing(0);
    body->addLayout(main, 1);
    m_header = createHeader();
    main->addWidget(m_header);

    m_desk = new QSplitter(Qt::Horizontal, m_workspace);
    m_desk->setObjectName("workbenchDesk");
    m_center = new QSplitter(Qt::Horizontal);
    m_center->setObjectName("workbenchSplitter");
    for (auto *splitter : {m_desk, m_center}) {
        splitter->setChildrenCollapsible(false);
        splitter->setHandleWidth(5);
        splitter->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    }
    m_center->addWidget(m_chat);
    m_center->addWidget(m_canvas);
    m_desk->addWidget(m_center);
    m_desk->addWidget(m_properties);
    main->addWidget(m_desk, 1);
    connect(m_center, &QSplitter::splitterMoved, this, [this] {
        m_chatPercent = qBound(22, percent(m_center, 0), 70);
        QSettings().setValue(ChatSizeKey, m_chatPercent);
    });
    connect(m_desk, &QSplitter::splitterMoved, this, [this] {
        m_propertiesPercent = qBound(16, percent(m_desk, 1), 48);
        QSettings().setValue(PropertiesSizeKey, m_propertiesPercent);
        updateCenterLayout(m_center->width());
    });
    connect(m_commands.save, &QAction::visibleChanged, this, &P2GWorkbench::updateLayout);
    connect(m_commands.output, &QAction::visibleChanged, this, &P2GWorkbench::updateLayout);
    setActions({});
    retranslateUi();
    updateLayout();
}

void P2GWorkbench::createNavigation()
{
    m_navigation = new QScrollArea(m_workspace);
    m_navigation->setFrameShape(QFrame::NoFrame);
    m_navigation->setWidgetResizable(true);
    m_navigation->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *rail = new QWidget;
    rail->setObjectName("workbenchNavigation");
    m_navigation->setWidget(rail);
    auto *layout = new QVBoxLayout(rail);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(4);

    auto *brand = new QHBoxLayout;
    brand->setContentsMargins(8, 2, 0, 10);
    m_brandIcon = new QLabel(rail);
    brand->addWidget(m_brandIcon);
    auto *name = new QLabel(QStringLiteral("Blueprint"), rail);
    name->setObjectName("workbenchBrand");
    brand->addWidget(name, 1);
    layout->addLayout(brand);
    const auto entry = [rail, layout](const char *id, QAction *action, const char *role = "navigation") {
        auto *tool = button(rail, id, role, action);
        tool->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        layout->addWidget(tool);
    };
    entry("workbenchHome", m_commands.home);
    entry("workbenchNewProject", m_commands.newProject, "new");
    entry("workbenchOpenProject", m_commands.openProject);
    entry("workbenchHistory", m_commands.history);
    layout->addSpacing(8);
    entry("workbenchNodeLibrary", m_library);
    entry("workbenchTemplates", m_templates);
    layout->addSpacing(10);
    m_recentTitle = new QLabel(rail);
    m_recentTitle->setProperty("role", "section");
    m_recentTitle->setIndent(10);
    m_recentTitle->hide();
    layout->addWidget(m_recentTitle);
    m_recentLayout = new QVBoxLayout;
    layout->addLayout(m_recentLayout);
    layout->addStretch(1);
    entry("workbenchSettings", m_commands.settings);
}

QWidget *P2GWorkbench::createHeader()
{
    auto *header = new QWidget(m_workspace);
    header->setObjectName("workbenchHeader");
    // Do not let the wide row's size hint prevent the resize event that
    // switches the row to icons and collapses the side panels.
    header->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto *layout = new QHBoxLayout(header);
    layout->setContentsMargins(8, 2, 8, 2);
    layout->setSpacing(4);
    const auto tool = [layout, header](const char *id, Icon glyph) {
        auto *item = button(header, id, "tool");
        item->setIcon(icon(glyph));
        item->setToolButtonStyle(Qt::ToolButtonIconOnly);
        layout->addWidget(item);
        return item;
    };
    m_toggleNavigation = tool("workbenchToggleNavigation", Icon::PanelLeft);
    m_toggleNavigation->setCheckable(true);
    connect(m_toggleNavigation, &QToolButton::clicked, this, &P2GWorkbench::setNavigationVisible);
    m_projectName = new QLabel(header);
    m_projectName->setObjectName("workbenchProjectName");
    m_projectName->setTextFormat(Qt::PlainText);
    m_projectName->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_projectName->installEventFilter(this);
    layout->addWidget(m_projectName, 1);

    auto *modes = new QWidget(header);
    modes->setObjectName("workbenchModes");
    auto *group = new QButtonGroup(modes);
    auto *strip = new QHBoxLayout(modes);
    strip->setContentsMargins(2, 2, 2, 2);
    strip->setSpacing(2);
    const auto modeButton = [this, modes, group, strip](const char *id, Icon glyph, Mode mode) {
        auto *item = button(modes, id, "mode");
        item->setIcon(icon(glyph));
        item->setCheckable(true);
        group->addButton(item, int(mode));
        strip->addWidget(item);
        connect(item, &QToolButton::clicked, this, [this, mode] {
            setMode(mode);
            if (mode == Mode::Chat) m_chat->setFocus(Qt::OtherFocusReason);
        });
        return item;
    };
    m_chatMode = modeButton("workbenchModeChat", Icon::Chat, Mode::Chat);
    m_blueprintMode = modeButton("workbenchModeBlueprint", Icon::Blueprint, Mode::Blueprint);
    m_splitMode = modeButton("workbenchModeSplit", Icon::Split, Mode::Split);
    layout->addWidget(modes);
    layout->addSpacing(4);
    m_save = tool("workbenchSave", Icon::Save);
    m_save->setDefaultAction(m_commands.save);
    m_output = tool("workbenchOutput", Icon::PanelBottom);
    m_output->setDefaultAction(m_commands.output);
    m_toggleProperties = tool("workbenchToggleProperties", Icon::PanelRight);
    m_toggleProperties->setCheckable(true);
    connect(m_toggleProperties, &QToolButton::clicked, this, &P2GWorkbench::setPropertiesVisible);
    m_run = button(header, "workbenchRun", "primary", m_commands.run);
    layout->addWidget(m_run);
    m_more = tool("workbenchMore", Icon::More);
    auto *menu = new QMenu(m_more);
    menu->setToolTipsVisible(true);
    menu->addActions({m_commands.home, m_commands.newProject, m_commands.openProject});
    m_recentMenu = menu->addMenu(QString());
    m_recentMenu->setToolTipsVisible(true);
    m_recentMenu->menuAction()->setVisible(false);
    menu->addActions({m_commands.history, m_commands.save});
    menu->addSeparator();
    menu->addActions({m_library, m_templates, m_commands.output, m_commands.settings});
    m_more->setMenu(menu);
    m_more->setPopupMode(QToolButton::InstantPopup);
    return header;
}

void P2GWorkbench::setActions(const Actions &actions)
{
    // Keep local captions and icons independent of the menu and toolbar. Always
    // dispatch through the original action so its permission checks still apply.
    for (const auto &connection : std::as_const(m_bindings)) disconnect(connection);
    m_bindings.clear();
    const auto bind = [this](QAction *local, QAction *source) {
        const auto clear = [local] {
            local->setEnabled(false);
            local->setVisible(false);
        };
        if (!source) return clear();
        const auto sync = [local, source] {
            local->setVisible(source->isVisible());
            local->setEnabled(source->isEnabled());
            local->setCheckable(source->isCheckable());
            local->setChecked(source->isChecked());
            local->setToolTip(source->toolTip());
        };
        m_bindings << connect(source, &QAction::changed, local, sync)
                   << connect(source, &QObject::destroyed, local, clear)
                   << connect(local, &QAction::triggered, source, &QAction::trigger);
        sync();
    };
    bind(m_commands.newProject, actions.newProject);
    bind(m_commands.openProject, actions.openProject);
    bind(m_commands.history, actions.history);
    bind(m_commands.settings, actions.settings);
    bind(m_commands.run, actions.run);
    bind(m_commands.save, actions.save);
    bind(m_commands.home, actions.home);
    bind(m_commands.output, actions.output);
    updateLayout();
}

void P2GWorkbench::setOutputBar(QWidget *bar)
{
    if (bar == m_outputBar) return;
    if (m_outputBar) {
        m_outputBar->hide();
        m_outputBar->deleteLater();
    }
    m_outputBar = bar;
    if (bar) {
        m_workspace->layout()->addWidget(bar);
        bar->setVisible(!m_home);
    }
}

void P2GWorkbench::setHomeVisible(bool home, QWidget *landing)
{
    if (!home && !m_home) return;
    m_home = home;
    if (home && landing) setPage(landing);
    updateLayout();
    if (!home || !landing) setPage(m_workspace);
}

void P2GWorkbench::showReview(QWidget *review)
{
    if (m_home) return;
    setPage(review ? review : m_workspace);
    if (review) review->installEventFilter(this);
}

void P2GWorkbench::setPage(QWidget *page)
{
    auto *current = m_pages->currentWidget();
    if (current == page) return;
    if (current != m_workspace) current->removeEventFilter(this);
    if (page != m_workspace) m_pages->addWidget(page);
    m_pages->setCurrentWidget(page);
    // The host may resume the same review or landing page. Leaving it in the
    // stack would let its minimum size constrain the canvas while hidden.
    if (current != m_workspace) m_pages->removeWidget(current);
}

void P2GWorkbench::setProjectName(const QString &name)
{
    m_title = name;
    m_projectName->setToolTip(QStringLiteral("<qt>%1</qt>").arg(name.toHtmlEscaped()));
    m_projectName->setAccessibleName(name);
    updateProjectTitle();
}

void P2GWorkbench::updateProjectTitle()
{
    m_projectName->setText(m_projectName->fontMetrics().elidedText(
        m_title, Qt::ElideMiddle, m_projectName->contentsRect().width()));
}

void P2GWorkbench::setRecentProjects(const QStringList &directories)
{
    while (auto *item = m_recentLayout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    m_recentMenu->clear();
    for (const auto &directory : directories) {
        if (!QDir::isAbsolutePath(directory)) continue;
        const auto path = QDir::toNativeSeparators(directory);
        const auto title = QDir(directory).dirName();
        auto caption = m_recentMenu->fontMetrics().elidedText(path, Qt::ElideMiddle, 420);
        auto *entry = m_recentMenu->addAction(icon(Icon::Project), caption.replace('&', "&&"));
        auto *recent = button(m_navigation->widget(), "workbenchRecentProject", "navigation", entry);
        recent->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        recent->setAccessibleName(path);
        entry->setIconText(recent->fontMetrics().elidedText(title.isEmpty() ? path : title, Qt::ElideMiddle,
                                                           m_navigation->width() - 90).replace('&', "&&"));
        entry->setToolTip(QStringLiteral("<qt>%1</qt>").arg(path.toHtmlEscaped()));
        entry->setEnabled(m_commands.openProject->isEnabled());
        connect(m_commands.openProject, &QAction::enabledChanged, entry, &QAction::setEnabled);
        connect(entry, &QAction::triggered, this, [this, directory] {
            if (m_commands.openProject->isEnabled()) emit recentProjectRequested(directory);
        });
        m_recentLayout->addWidget(recent);
    }
    m_recentTitle->setVisible(!m_recentMenu->isEmpty());
    m_recentMenu->menuAction()->setVisible(!m_recentMenu->isEmpty());
}

void P2GWorkbench::setMode(Mode mode)
{
    if (m_mode == mode) return;
    m_mode = mode;
    m_showNarrowNavigation = m_showNarrowProperties = false;
    QSettings().setValue(ModeKey, int(mode));
    updateLayout();
    emit modeChanged(mode);
}

bool P2GWorkbench::isNavigationVisible() const { return !m_navigation->isHidden(); }
bool P2GWorkbench::isPropertiesVisible() const { return !m_properties->isHidden(); }

void P2GWorkbench::setNavigationVisible(bool visible)
{
    m_navigationEnabled = m_showNarrowNavigation = visible;
    if (visible) m_showNarrowProperties = false;
    QSettings().setValue(NavigationKey, visible);
    updateLayout();
}

void P2GWorkbench::setPropertiesVisible(bool visible)
{
    m_propertiesEnabled = m_showNarrowProperties = visible;
    if (visible) m_showNarrowNavigation = false;
    QSettings().setValue(PropertiesKey, visible);
    updateLayout();
}

void P2GWorkbench::resetLayout()
{
    QSettings().remove("ui/workbench");
    m_propertiesPercent = 25;
    m_chatPercent = 34;
    m_propertiesEnabled = m_navigationEnabled = true;
    m_showNarrowNavigation = m_showNarrowProperties = false;
    if (m_mode == Mode::Blueprint) updateLayout();
    else setMode(Mode::Blueprint);
}

void P2GWorkbench::retranslateUi()
{
    m_brandIcon->setPixmap(icon(Icon::Brand).pixmap(QSize(26, 26), devicePixelRatioF()));
    m_commands.home->setText(tr("Home"));
    m_commands.newProject->setText(tr("New project"));
    m_commands.openProject->setText(tr("Open project"));
    m_commands.history->setText(tr("Project history"));
    m_commands.save->setText(tr("Save"));
    m_commands.run->setText(tr("Run"));
    m_commands.output->setText(tr("Output"));
    m_commands.settings->setText(tr("AI settings"));
    m_library->setText(tr("Node library"));
    m_templates->setText(tr("Templates"));
    m_recentTitle->setText(tr("Recent projects"));
    m_recentMenu->setTitle(m_recentTitle->text());
    describe(m_chatMode, tr("Chat"));
    describe(m_blueprintMode, tr("Blueprint"));
    describe(m_splitMode, tr("Split"));
    describe(m_toggleNavigation, tr("Toggle navigation"));
    describe(m_toggleProperties, tr("Toggle properties"));
    describe(m_more, tr("More actions"));
    updateProjectTitle();
}

void P2GWorkbench::updateLayout()
{
    const bool hadNavigation = isNavigationVisible();
    const bool hadProperties = isPropertiesVisible();
    const bool split = m_mode == Mode::Split;
    const bool narrowNav = width() < (split ? 1220 : m_mode == Mode::Chat ? 750 : 1060);
    const bool narrowProps = width() < (split ? 1000 : 750);
    if (!narrowNav) m_showNarrowNavigation = false;
    if (!narrowProps) m_showNarrowProperties = false;
    const bool navigation = !m_home && m_navigationEnabled && (!narrowNav || m_showNarrowNavigation);
    const bool properties = !m_home && m_mode != Mode::Chat && m_propertiesEnabled
        && (!narrowProps || m_showNarrowProperties) && (!navigation || width() >= 950);
    m_navigation->setFixedWidth(qBound(222, fontMetrics().height() * 11, 290));
    m_navigation->setVisible(navigation);
    m_header->setVisible(!m_home);
    if (m_outputBar) m_outputBar->setVisible(!m_home);
    m_chat->setVisible(!m_home && m_mode != Mode::Blueprint);
    m_canvas->setVisible(m_home || m_mode != Mode::Chat);
    m_properties->setVisible(properties);
    m_toggleNavigation->setChecked(navigation);
    m_toggleProperties->setChecked(properties);
    m_toggleProperties->setEnabled(m_mode != Mode::Chat);
    m_chatMode->setChecked(m_mode == Mode::Chat);
    m_blueprintMode->setChecked(m_mode == Mode::Blueprint);
    m_splitMode->setChecked(split);

    const int available = qMax(1, width() - (navigation ? m_navigation->width() : 0));
    for (auto *item : {m_chatMode, m_blueprintMode, m_splitMode, m_run})
        item->setToolButtonStyle(available < 690 ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
    m_save->setVisible(available >= 480 && m_commands.save->isVisible());
    m_output->setVisible(available >= 540 && m_commands.output->isVisible());
    const int detailsWidth = properties ? qMax(210, available * m_propertiesPercent / 100) : 0;
    if (properties) m_desk->setSizes({qMax(1, available - detailsWidth), detailsWidth});
    updateCenterLayout(available - detailsWidth);
    if (navigation != hadNavigation) emit navigationVisibilityChanged(navigation);
    if (properties != hadProperties) emit propertiesVisibilityChanged(properties);
}

void P2GWorkbench::updateCenterLayout(int width)
{
    if (m_home || m_mode != Mode::Split) return;
    // Dragging the inspector can narrow the work area without a window resize.
    // Stack the two live panes when there is no room to edit side by side.
    const bool sideBySide = width >= 660;
    m_center->setOrientation(sideBySide ? Qt::Horizontal : Qt::Vertical);
    if (sideBySide) {
        const int usable = width - m_center->handleWidth();
        const int chat = qBound(260, usable * m_chatPercent / 100, usable - 300);
        m_center->setSizes({chat, usable - chat});
    } else {
        m_center->setSizes({m_chatPercent * 10, (100 - m_chatPercent) * 10});
    }
}

bool P2GWorkbench::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_projectName && event->type() == QEvent::Resize) updateProjectTitle();
    // Hiding or minimizing the main window also sends Hide to its children.
    // Leave the review only when the review itself was explicitly hidden.
    if (event->type() == QEvent::Hide && !event->spontaneous()
        && watched == m_pages->currentWidget() && m_pages->currentWidget()->isHidden())
        showReview(nullptr);
    return QWidget::eventFilter(watched, event);
}

void P2GWorkbench::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange || event->type() == QEvent::PaletteChange
        || event->type() == QEvent::FontChange
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        || event->type() == QEvent::DevicePixelRatioChange
#endif
    ) {
        retranslateUi();
        updateLayout();
    }
}

void P2GWorkbench::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateLayout();
}
