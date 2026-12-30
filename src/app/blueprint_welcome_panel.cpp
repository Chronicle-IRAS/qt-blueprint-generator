#include "app/blueprint_welcome_panel.h"
#include "app/p2g_style.h"
#include "app/project_paths.h"
#include "workspace/workspace_file_policy.h"

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QDropEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

namespace {
using P2GStyle::Icon;
using P2GStyle::Tone;
using P2GStyle::icon;

constexpr int PromptLimit = 4096;
constexpr int NavigationThreshold = 940;

QPushButton *button(QWidget *parent, const QString &name, const char *role, Icon glyph,
                    Tone tone = Tone::Normal)
{
    auto *result = new QPushButton(icon(glyph, tone), {}, parent);
    result->setObjectName(name);
    result->setProperty("role", role);
    result->setIconSize(QSize(18, 18));
    result->setCursor(Qt::PointingHandCursor);
    return result;
}

void describe(QPushButton *button, const QString &text)
{
    button->setToolTip(text);
    button->setAccessibleName(text);
}

QLabel *label(QWidget *parent, const char *name, const char *role)
{
    auto *result = new QLabel(parent);
    result->setObjectName(name);
    result->setProperty("role", role);
    result->setTextFormat(Qt::PlainText);
    return result;
}

// Paint in the prototype's coordinate system so the tile edges and background
// dots retain their spacing on fractional scale factors and across themes.
class BlueprintArt final : public QLabel
{
public:
    explicit BlueprintArt(QWidget *parent) : QLabel(parent)
    {
        setObjectName("welcomeIcon");
        setFixedSize(240, 110);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const auto &colors = P2GStyle::colors(palette());
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(colors.muted);
        painter.setOpacity(0.32);
        QPainterPath field;
        field.addRoundedRect(QRectF(10, 10, 220, 96), 45, 45);
        for (int x = 12; x < 230; x += 9)
            for (int y = 13; y < 106; y += 9)
                if (field.contains({qreal(x), qreal(y)}))
                    painter.drawEllipse(QPointF(x, y), 0.85, 0.85);
        painter.setOpacity(1);
        QPen pen(colors.hot, 1.6, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
        pen.setDashPattern({2.5, 2.0});
        painter.setPen(pen);
        painter.drawPolyline(QPolygonF{{42, 64}, {79, 44}, {118, 64}, {166, 39}, {208, 61}});
        pen.setStyle(Qt::SolidLine);
        painter.setPen(pen);
        painter.setBrush(colors.card);
        for (const auto point : {QPoint(42, 64), QPoint(208, 61)}) painter.drawEllipse(point, 5, 5);
        for (const auto point : {QPoint(60, 24), QPoint(184, 84)}) {
            painter.drawLine(point - QPoint(6, 0), point + QPoint(6, 0));
            painter.drawLine(point - QPoint(0, 6), point + QPoint(0, 6));
        }
        for (int y : {69, 52, 35}) {
            painter.save();
            painter.translate(120, y);
            painter.setBrush(y == 69 ? colors.wash : y == 52 ? colors.card : QColor("#c65d36"));
            painter.drawPolygon(QPolygonF{{-41, 0}, {0, -22}, {41, 0}, {41, 8}, {0, 30}, {-41, 8}});
            if (y == 35) {
                QLinearGradient tile(0, -22, 0, 22);
                tile.setColorAt(0, QColor("#fbaa75"));
                tile.setColorAt(1, QColor("#d8693c"));
                painter.setBrush(tile);
                painter.drawPolygon(QPolygonF{{-41, 0}, {0, -22}, {41, 0}, {0, 22}});
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(Qt::white, 2));
                painter.drawPolygon(QPolygonF{{-15, 0}, {0, -8}, {15, 0}, {0, 8}});
            } else {
                painter.drawPolyline(QPolygonF{{-41, 0}, {0, 22}, {41, 0}});
                painter.drawLine(0, 22, 0, 30);
            }
            painter.restore();
        }
    }
};

QString projectFromDrop(const QMimeData *data)
{
    if (!data || !data->hasUrls()) return {};
    const auto urls = data->urls();
    if (urls.size() != 1) return {};
    const auto &url = urls.first();
    if (!url.isLocalFile() || !url.authority().isEmpty() || url.hasFragment() || url.hasQuery())
        return {};
    const auto path = QDir::fromNativeSeparators(url.toLocalFile());
    if (!QDir::isAbsolutePath(path) || path.startsWith("//")) return {};
    return BlueprintWelcomePanel::projectDirectoryForPath(path);
}
}

QString BlueprintWelcomePanel::projectDirectoryForPath(const QString &path)
{
    if (path.trimmed().isEmpty() || !WorkspaceFilePolicy::validatePathSpelling(path)) return {};
    const QFileInfo item(path);
    if (item.isDir())
        return ProjectPaths::locate(path);
    const QFileInfo blueprint(item.dir(), "blueprint.json");
    // Respect the filesystem's case rules. Never silently open a different
    // file just because there is a blueprint.json in the same folder.
    if (item.fileName().compare("blueprint.json", Qt::CaseInsensitive) == 0
        && item.isFile() && blueprint.isFile() && item == blueprint)
        return item.absolutePath();
    return {};
}

BlueprintWelcomePanel::BlueprintWelcomePanel(QAction *createProject, QAction *openProject, QWidget *parent)
    : QFrame(parent)
{
    setObjectName("welcomePanel");
    setAcceptDrops(true);
    setAttribute(Qt::WA_NoMousePropagation);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    auto *panel = new QHBoxLayout(this);
    panel->setContentsMargins(0, 0, 0, 0);
    panel->setSpacing(0);
    buildNavigation(createProject, openProject);
    panel->addWidget(m_navigation);
    buildComposer();
    panel->addWidget(m_main, 1);
    const auto enableDraft = [this](bool enabled) {
        m_composer->setEnabled(enabled);
        m_chips->setEnabled(enabled);
        m_templates->setEnabled(enabled);
        m_return->setEnabled(enabled);
    };
    enableDraft(createProject->isEnabled());
    connect(createProject, &QAction::enabledChanged, this, enableDraft);
    retranslateUi();
    refreshTheme();
    setFocusProxy(m_prompt);
    if (parent) parent->installEventFilter(this);
}

void BlueprintWelcomePanel::buildNavigation(QAction *createProject, QAction *openProject)
{
    m_navigation = new QScrollArea(this);
    m_navigation->setFrameShape(QFrame::NoFrame);
    m_navigation->setWidgetResizable(true);
    m_navigation->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *rail = new QFrame;
    rail->setObjectName("homeNavigation");
    m_navigation->setWidget(rail);
    auto *layout = new QVBoxLayout(rail);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(4);

    auto *brand = new QHBoxLayout;
    brand->setContentsMargins(8, 2, 0, 10);
    m_brandIcon = new QLabel(rail);
    brand->addWidget(m_brandIcon);
    auto *name = new QLabel(QStringLiteral("Blueprint"), rail);
    name->setObjectName("homeBrand");
    brand->addWidget(name, 1);
    m_closeNavigation = button(rail, "homeNavigationClose", "tool", Icon::PanelLeft, Tone::Muted);
    brand->addWidget(m_closeNavigation);
    layout->addLayout(brand);

    for (auto *action : {createProject, openProject}) {
        const bool create = action == createProject;
        auto *entry = button(rail, action->objectName() + "Button", create ? "new" : "navigation",
                             create ? Icon::Plus : Icon::Folder);
        if (!create) m_openButton = entry;
        layout->addWidget(entry);
        auto *keys = new QHBoxLayout(entry);
        keys->setContentsMargins(0, 0, 10, 0);
        auto *shortcut = new QLabel(entry);
        shortcut->setObjectName(action->objectName() + "Shortcut");
        shortcut->setProperty("role", "shortcut");
        shortcut->setAttribute(Qt::WA_TransparentForMouseEvents);
        keys->addStretch();
        keys->addWidget(shortcut);
        const auto sync = [action, entry, shortcut] {
            entry->setText(action->text());
            entry->setEnabled(action->isEnabled());
            entry->setToolTip(action->toolTip());
            shortcut->setText(action->shortcut().toString(QKeySequence::NativeText));
        };
        sync();
        connect(action, &QAction::changed, entry, sync);
        connect(entry, &QPushButton::clicked, action, &QAction::trigger);
    }
    m_templates = button(rail, "homeTemplates", "navigation", Icon::Templates);
    connect(m_templates, &QPushButton::clicked, this, &BlueprintWelcomePanel::showTemplates);
    layout->addWidget(m_templates);
    m_example = button(rail, "tryExampleButton", "navigation", Icon::Play);
    connect(m_example, &QPushButton::clicked, this, &BlueprintWelcomePanel::exampleRequested);
    layout->addWidget(m_example);
    layout->addSpacing(12);

    m_recent = button(rail, "welcomeRecentProjects", "navigation", Icon::History);
    m_recent->setMenu(new QMenu(m_recent));
    m_recent->setEnabled(openProject->isEnabled());
    connect(openProject, &QAction::enabledChanged, m_recent, &QWidget::setEnabled);
    layout->addWidget(m_recent);
    m_noRecent = label(rail, "homeNoRecent", "muted");
    m_noRecent->setIndent(12);
    layout->addWidget(m_noRecent);
    auto *recentEntries = new QWidget(rail);
    recentEntries->setEnabled(openProject->isEnabled());
    connect(openProject, &QAction::enabledChanged, recentEntries, &QWidget::setEnabled);
    m_recentList = new QVBoxLayout(recentEntries);
    m_recentList->setContentsMargins(0, 0, 0, 0);
    m_recentList->setSpacing(4);
    layout->addWidget(recentEntries);
    layout->addStretch();
    m_theme = button(rail, "homeTheme", "navigation", Icon::Moon);
    connect(m_theme, &QPushButton::clicked, this, &BlueprintWelcomePanel::themeToggleRequested);
    layout->addWidget(m_theme);
    setRecentProjects({});
}

void BlueprintWelcomePanel::buildComposer()
{
    m_main = new QWidget(this);
    auto *page = new QVBoxLayout(m_main);
    page->setContentsMargins(12, 8, 12, 10);
    page->setSpacing(6);
    auto *header = new QHBoxLayout;
    m_toggle = button(m_main, "homeNavigationToggle", "tool", Icon::PanelLeft);
    header->addWidget(m_toggle);
    m_crumb = label(m_main, "homeCrumb", "muted");
    header->addWidget(m_crumb);
    m_return = button(m_main, "homeReturn", "outline", Icon::Back);
    connect(m_return, &QPushButton::clicked, this, &BlueprintWelcomePanel::returnRequested);
    header->addWidget(m_return);
    header->addStretch();
    m_modeHint = label(m_main, "welcomeHint", "muted");
    header->addWidget(m_modeHint);
    m_settings = button(m_main, "homeSettings", "tool", Icon::Settings);
    connect(m_settings, &QPushButton::clicked, this, &BlueprintWelcomePanel::settingsRequested);
    header->addWidget(m_settings);
    page->addLayout(header);
    connect(m_toggle, &QPushButton::clicked, this, [this] {
        if (width() < NavigationThreshold) m_showCompactNavigation = !m_showCompactNavigation;
        else m_collapsed = !m_collapsed;
        adaptToViewport();
    });
    connect(m_closeNavigation, &QPushButton::clicked, m_toggle, &QPushButton::click);

    auto *scroll = new QScrollArea(m_main);
    scroll->setProperty("role", "clear");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    page->addWidget(scroll, 1);
    auto *surface = new QWidget;
    scroll->setWidget(surface);
    surface->setAutoFillBackground(false);
    auto *center = new QHBoxLayout(surface);
    center->setContentsMargins(2, 4, 2, 4);
    auto *hero = new QWidget(surface);
    hero->setMaximumWidth(710);
    center->addWidget(hero);
    auto *column = new QVBoxLayout(hero);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(16);
    column->addStretch(2);
    m_icon = new BlueprintArt(hero);
    column->addWidget(m_icon, 0, Qt::AlignHCenter);
    m_title = label(hero, "welcomeTitle", "hero");
    m_title->setAlignment(Qt::AlignCenter);
    m_title->setWordWrap(true);
    column->addWidget(m_title);
    m_composer = new QFrame(hero);
    m_composer->setObjectName("homeComposer");
    m_composer->setProperty("role", "composer");
    column->addWidget(m_composer);
    auto *editor = new QVBoxLayout(m_composer);
    editor->setContentsMargins(12, 12, 12, 12);
    editor->setSpacing(4);
    m_prompt = new QPlainTextEdit(m_composer);
    m_prompt->setObjectName("homePrompt");
    m_prompt->setProperty("role", "prompt");
    m_prompt->setTabChangesFocus(true);
    // A dropped project should reach the viewport's existing open flow, even
    // when the pointer is over the editor. Never paste its URL into a request.
    m_prompt->setAcceptDrops(false);
    m_prompt->viewport()->setAcceptDrops(false);
    m_prompt->installEventFilter(this);
    editor->addWidget(m_prompt);

    auto *tools = new QHBoxLayout;
    tools->setSpacing(6);
    m_insert = button(m_composer, "homeInsertTemplate", "tool", Icon::Plus);
    connect(m_insert, &QPushButton::clicked, this, &BlueprintWelcomePanel::showTemplates);
    tools->addWidget(m_insert);
    m_target = label(m_composer, "homeTarget", "muted");
    m_target->setText(QStringLiteral("Qt Widgets"));
    tools->addWidget(m_target);
    tools->addStretch();
    m_mode = new QComboBox(m_composer);
    m_mode->setObjectName("homeMode");
    m_mode->setProperty("role", "tool");
    m_mode->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_mode->addItem(QString(), "local");
    m_mode->addItem(QString(), "ai");
    tools->addWidget(m_mode);
    m_preview = button(m_composer, "homePreview", "primary", Icon::ArrowUp, Tone::OnPrimary);
    m_preview->setFixedSize(36, 36);
    connect(m_preview, &QPushButton::clicked, this, &BlueprintWelcomePanel::submit);
    tools->addWidget(m_preview);
    editor->addLayout(tools);

    m_feedback = label(hero, "homeFeedback", "error");
    m_feedback->setAlignment(Qt::AlignCenter);
    m_feedback->setWordWrap(true);
    m_feedback->hide();
    column->addWidget(m_feedback);
    m_chips = new QWidget(hero);
    auto *chips = new QHBoxLayout(m_chips);
    chips->setContentsMargins(0, 4, 0, 0);
    chips->setSpacing(8);
    column->addWidget(m_chips, 0, Qt::AlignHCenter);
    column->addStretch(3);
    m_templateMenu = new QMenu(this);
    m_templateMenu->setObjectName("homeTemplateMenu");
    m_templateMenu->setToolTipsVisible(true);
    const auto addSample = [this, chips](const char *name, Icon glyph) {
        auto *chip = button(m_chips, name, "chip", glyph, Tone::Accent);
        chips->addWidget(chip);
        auto *action = m_templateMenu->addAction(chip->icon(), QString());
        connect(chip, &QPushButton::clicked, action, &QAction::trigger);
        connect(action, &QAction::changed, chip, [chip, action] {
            chip->setText(action->text());
            chip->setToolTip(action->toolTip());
        });
        connect(action, &QAction::triggered, this, [this, action] {
            if (!m_templates->isEnabled()) return;
            setPrompt(action->data().toString());
            focusPrompt();
        });
    };
    addSample("homeCounterTemplate", Icon::Count);
    addSample("homeFileTemplate", Icon::File);
    addSample("homeStationsTemplate", Icon::Todo);
    m_dropHint = label(m_main, "welcomeDropHint", "muted");
    m_dropHint->setWordWrap(true);
    m_dropHint->setAlignment(Qt::AlignCenter);
    page->addWidget(m_dropHint);

    connect(m_prompt, &QPlainTextEdit::textChanged, this, [this] {
        validatePrompt(false);
    });
    connect(m_mode, &QComboBox::currentIndexChanged, this, [this] {
        updateModeHint();
        validatePrompt(false);
        adaptToViewport();
    });
}

QSize BlueprintWelcomePanel::sizeHint() const
{
    return {1080, 700};
}

void BlueprintWelcomePanel::setRecentProjects(const QStringList &directories)
{
    auto *menu = m_recent->menu();
    menu->setToolTipsVisible(true);
    menu->clear();
    while (auto *item = m_recentList->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const auto &directory : directories) {
        if (!QDir::isAbsolutePath(directory)) continue;
        const QString path = QDir::toNativeSeparators(directory);
        auto title = menu->fontMetrics().elidedText(path, Qt::ElideMiddle, 420);
        auto *entry = menu->addAction(title.replace('&', "&&"));
        const auto tip = QStringLiteral("<qt>%1</qt>").arg(path.toHtmlEscaped());
        entry->setToolTip(tip);
        connect(entry, &QAction::triggered, this, [this, directory] {
            if (m_openButton->isEnabled()) emit projectDropped(directory);
        });

        if (m_recentList->count() >= 4) continue;
        auto *item = button(m_recentList->parentWidget(), "homeRecentEntry", "navigation", Icon::File, Tone::Muted);
        const QFileInfo folder(directory);
        const auto name = folder.fileName() == "blueprint" ? folder.dir().dirName() : folder.fileName();
        auto caption = item->fontMetrics().elidedText(name.isEmpty() ? path : name, Qt::ElideRight, 130);
        item->setText(caption.replace('&', "&&"));
        item->setAccessibleName(path);
        item->setToolTip(tip);
        connect(item, &QPushButton::clicked, entry, &QAction::trigger);
        m_recentList->addWidget(item);
    }
    m_recent->setVisible(!menu->isEmpty());
    m_noRecent->setVisible(menu->isEmpty());
}

void BlueprintWelcomePanel::setExampleEnabled(bool enabled)
{
    m_example->setEnabled(enabled);
}

void BlueprintWelcomePanel::setReturnAvailable(bool available)
{
    if (m_returnAvailable == available) return;
    m_returnAvailable = available;
    adaptToViewport();
}

QString BlueprintWelcomePanel::prompt() const
{
    return m_prompt->toPlainText();
}

bool BlueprintWelcomePanel::useAi() const
{
    return m_mode->currentData() == "ai";
}

void BlueprintWelcomePanel::setPrompt(const QString &text)
{
    if (text.isEmpty()) {
        // A completed draft starts a fresh input history on the next visit.
        m_prompt->clear();
        return;
    }
    if (prompt() == text) return;
    // Template selection and changes brought back from preview are undoable.
    m_prompt->selectAll();
    m_prompt->insertPlainText(text);
}

void BlueprintWelcomePanel::setUseAi(bool enabled)
{
    m_mode->setCurrentIndex(enabled ? 1 : 0);
}

void BlueprintWelcomePanel::setDraftFeedback(const QString &message)
{
    m_feedback->setText(message);
    m_feedback->setVisible(!message.isEmpty());
}

void BlueprintWelcomePanel::focusPrompt()
{
    m_showCompactNavigation = false;
    adaptToViewport();
    m_prompt->setFocus(Qt::OtherFocusReason);
}

void BlueprintWelcomePanel::showTemplates()
{
    if (!m_templates->isEnabled()) return;
    auto *anchor = sender() == m_templates && m_templates->isVisible() ? m_templates : m_insert;
    m_templateMenu->popup(anchor->mapToGlobal(QPoint(0, anchor->height())));
}

bool BlueprintWelcomePanel::validatePrompt(bool showEmpty)
{
    // QTextDocument includes a final paragraph separator in its character count.
    if (m_prompt->document()->characterCount() - 1 > PromptLimit)
        setDraftFeedback(tr("Shorten your description to 4096 characters or fewer."));
    else if (showEmpty && prompt().trimmed().isEmpty())
        setDraftFeedback(tr("Describe your app or choose a template first."));
    else {
        setDraftFeedback({});
        return true;
    }
    return false;
}

void BlueprintWelcomePanel::submit()
{
    if (!m_preview->isEnabled() || m_composing) return;
    if (!validatePrompt(true)) {
        focusPrompt();
        return;
    }
    emit draftRequested(prompt(), useAi());
}

void BlueprintWelcomePanel::adaptToViewport()
{
    // Reserve the rail only when it fits. In a very narrow window it replaces
    // the content temporarily, with a close button at its top.
    const bool compact = width() < NavigationThreshold;
    if (!compact) m_showCompactNavigation = false;
    const bool navigation = compact ? m_showCompactNavigation : !m_collapsed;
    const int railWidth = qMax(qBound(222, fontMetrics().height() * 11, 290),
                               m_navigation->widget()->minimumSizeHint().width());
    const bool menuOnly = navigation && width() < railWidth + 345;
    const int area = width() - (navigation && !menuOnly ? railWidth : 0);
    m_navigation->setFixedWidth(menuOnly ? width() : railWidth);
    m_navigation->setVisible(navigation);
    m_main->setVisible(!menuOnly);
    m_closeNavigation->setVisible(menuOnly);
    m_crumb->setVisible(!m_returnAvailable && area > 340);
    m_return->setVisible(m_returnAvailable);
    const int titleWidth = m_returnAvailable ? m_return->sizeHint().width() : m_crumb->sizeHint().width();
    m_modeHint->setVisible(area >= qMax(580, titleWidth + m_modeHint->sizeHint().width() + 130));
    m_icon->setVisible(height() >= 535 && area >= 330);
    m_title->setVisible(height() >= (area < 525 ? 413 : 337));
    m_prompt->setFixedHeight(height() < 320 ? 58 : height() < 455 ? 72 : 94);
    m_target->setVisible(area >= 430);
    m_chips->setVisible(height() >= 375 && area >= m_chips->sizeHint().width() + 54);
    m_dropHint->setVisible(m_dropReady || height() >= 486);
}

void BlueprintWelcomePanel::resizeEvent(QResizeEvent *event)
{
    QFrame::resizeEvent(event);
    adaptToViewport();
}

void BlueprintWelcomePanel::showEvent(QShowEvent *event)
{
    QFrame::showEvent(event);
    focusPrompt();
}

void BlueprintWelcomePanel::changeEvent(QEvent *event)
{
    QFrame::changeEvent(event);
    if (m_icon && event->type() == QEvent::PaletteChange) refreshTheme();
}

void BlueprintWelcomePanel::refreshTheme()
{
    m_brandIcon->setPixmap(icon(Icon::Brand, Tone::Accent).pixmap(QSize(26, 26), devicePixelRatioF()));
    const auto &colors = P2GStyle::colors(palette());
    m_theme->setIcon(icon(colors.bg.lightness() < 128 ? Icon::Sun : Icon::Moon));
    m_icon->update();
}

bool BlueprintWelcomePanel::event(QEvent *event)
{
    // At startup the canvas viewport also receives project drops. A project
    // can later keep its canvas live while the workbench hosts this page.
    if (event->type() == QEvent::ParentAboutToChange) {
        if (parentWidget()) parentWidget()->removeEventFilter(this);
        setDropReady(false);
    } else if (event->type() == QEvent::ParentChange && parentWidget()) {
        parentWidget()->installEventFilter(this);
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    if (m_icon && event->type() == QEvent::DevicePixelRatioChange) refreshTheme();
#endif
    return handleDrop(event) || QFrame::event(event);
}

bool BlueprintWelcomePanel::eventFilter(QObject *watched, QEvent *event)
{
    const auto type = event->type();
    if (watched == m_prompt) {
        if (type == QEvent::FocusIn || type == QEvent::FocusOut) {
            if (type == QEvent::FocusOut) m_composing = false;
            m_composer->setProperty("focused", type == QEvent::FocusIn);
            m_composer->style()->unpolish(m_composer);
            m_composer->style()->polish(m_composer);
            m_composer->update();
        } else if (type == QEvent::InputMethod) {
            m_composing = !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
        } else if (type == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
                && !(key->modifiers() & (Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier))) {
                if (!key->isAutoRepeat()) submit();
                return true;
            }
        }
    }
    return watched == parentWidget() && handleDrop(event);
}

bool BlueprintWelcomePanel::handleDrop(QEvent *event)
{
    const auto type = event->type();
    if (type == QEvent::DragLeave) {
        setDropReady(false);
        return false;
    }
    if (type != QEvent::DragEnter && type != QEvent::DragMove && type != QEvent::Drop)
        return false;
    if (!isVisible() || !m_openButton->isEnabled()) return false;

    auto *drop = static_cast<QDropEvent *>(event);
    const bool moving = type == QEvent::DragMove;
    const QString directory = moving ? QString() : projectFromDrop(drop->mimeData());
    if (!(drop->possibleActions() & Qt::CopyAction) || (moving ? !m_dropReady : directory.isEmpty())) {
        setDropReady(false);
        drop->ignore();
        return true;
    }
    // Never negotiate Move with the file manager. This is a path suggestion only.
    drop->setDropAction(Qt::CopyAction);
    drop->accept();
    setDropReady(type != QEvent::Drop);
    if (type == QEvent::Drop) emit projectDropped(directory);
    return true;
}

void BlueprintWelcomePanel::setDropReady(bool ready)
{
    if (ready == m_dropReady) return;
    m_dropReady = ready;
    m_dropHint->setText(ready ? tr("Release to choose a node library and open the project.")
                              : tr("Drop a project folder or blueprint.json here."));
    adaptToViewport();
}

void BlueprintWelcomePanel::updateModeHint()
{
    const auto hint = useAi() ? tr("Review the request before sending it to AI.")
                              : tr("Local rules work without an API key.");
    m_modeHint->setText(hint);
    m_mode->setToolTip(hint);
    m_mode->setAccessibleDescription(hint);
}

void BlueprintWelcomePanel::retranslateUi()
{
    describe(m_toggle, tr("Toggle navigation"));
    describe(m_closeNavigation, tr("Close navigation"));
    m_crumb->setText(tr("New project"));
    m_return->setText(tr("Return to project"));
    m_title->setText(tr("What would you like to build?"));
    m_prompt->setAccessibleName(tr("Describe your app"));
    m_prompt->setPlaceholderText(tr("Describe your idea to create an editable blueprint…"));
    m_prompt->setToolTip(tr("Enter to preview, Shift+Enter for a new line."));
    describe(m_insert, tr("Insert a template"));
    m_mode->setAccessibleName(tr("Generation mode"));
    m_mode->setItemText(0, tr("Local rules"));
    m_mode->setItemText(1, tr("AI assisted"));
    updateModeHint();
    describe(m_preview, tr("Preview blueprint"));
    describe(m_settings, tr("AI settings"));
    m_templates->setText(tr("Templates"));
    m_recent->setText(tr("Recent projects"));
    m_noRecent->setText(tr("No recent projects"));
    m_example->setText(tr("Try the offline example..."));
    m_example->setToolTip(tr("Review and run sample code without an API key. Online generation and AI revisions are disabled in the example."));
    m_theme->setText(tr("Switch theme"));
    m_dropHint->setText(m_dropReady ? tr("Release to choose a node library and open the project.")
                                    : tr("Drop a project folder or blueprint.json here."));

    const auto setTemplate = [](QAction *action, const QString &title, const QString &description) {
        action->setText(title);
        action->setToolTip(description);
        action->setData(description);
    };
    const auto samples = m_templateMenu->actions();
    setTemplate(samples.at(0), tr("Button counter"),
                tr("Button counter, initial value 8, increment by 20"));
    setTemplate(samples.at(1), tr("File organizer"),
                tr("Read a list of files, deduplicate, sort by name and display the results"));
    setTemplate(samples.at(2), tr("Weather stations"),
                tr("Read a list of weather stations, deduplicate, sort by altitude and display the results"));
    if (!m_feedback->isHidden() && (prompt().trimmed().isEmpty() || prompt().size() > PromptLimit))
        validatePrompt(true);
    adaptToViewport();
}
