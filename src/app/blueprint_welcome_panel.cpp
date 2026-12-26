#include "app/project_paths.h"
#include "app/blueprint_welcome_panel.h"

#include "ui/theme.h"
#include "workspace/workspace_file_policy.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QDropEvent>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPushButton>
#include <QVBoxLayout>

namespace {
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
    auto *panel = new QVBoxLayout(this);
    const auto label = [this](const char *name) {
        auto *text = new QLabel(this);
        text->setObjectName(name);
        text->setAlignment(Qt::AlignCenter);
        text->setTextFormat(Qt::PlainText);
        return text;
    };

    auto *heading = new QHBoxLayout;
    heading->addStretch();
    m_icon = label("welcomeIcon");
    const auto icon = QApplication::windowIcon();
    if (!icon.isNull()) m_icon->setPixmap(icon.pixmap(QSize(44, 44), devicePixelRatioF()));
    heading->addWidget(m_icon);
    m_title = label("welcomeTitle");
    auto font = m_title->font();
    font.setBold(true);
    font.setPointSizeF(font.pointSizeF() + 5);
    m_title->setFont(font);
    heading->addWidget(m_title);
    heading->addStretch();
    panel->addLayout(heading);

    m_actions = new QHBoxLayout;
    m_actions->setSpacing(EditorTheme::SpaceMedium);
    panel->addLayout(m_actions);
    m_shortcuts = new QWidget(this);
    auto *keys = new QHBoxLayout(m_shortcuts);
    keys->setContentsMargins(0, 0, 0, 0);
    keys->setSpacing(m_actions->spacing());
    for (auto *action : {createProject, openProject}) {
        auto *button = new QPushButton(this);
        if (action == openProject) m_openButton = button;
        const bool primary = action == createProject;
        if (primary) button->setProperty("role", "primary");
        button->setIcon(EditorTheme::icon(primary ? EditorTheme::Icon::New : EditorTheme::Icon::Open, primary));
        button->setObjectName(action->objectName() + "Button");
        m_actions->addWidget(button, 1);
        auto *shortcut = new QLabel(m_shortcuts);
        shortcut->setObjectName(action->objectName() + "Shortcut");
        shortcut->setProperty("role", "shortcut");
        shortcut->setAlignment(Qt::AlignCenter);
        keys->addWidget(shortcut, 1);
        const auto sync = [action, button, shortcut] {
            button->setText(action->text());
            button->setEnabled(action->isEnabled());
            button->setToolTip(action->toolTip());
            shortcut->setText(action->shortcut().toString(QKeySequence::NativeText));
            shortcut->setEnabled(action->isEnabled());
        };
        sync();
        connect(action, &QAction::changed, button, sync);
        connect(button, &QPushButton::clicked, action, &QAction::trigger);
    }
    panel->addWidget(m_shortcuts);
    m_recent = new QPushButton(EditorTheme::icon(EditorTheme::Icon::History), {}, this);
    m_recent->setObjectName("welcomeRecentProjects");
    m_recent->setMenu(new QMenu(m_recent));
    m_recent->hide();
    m_recent->setEnabled(openProject->isEnabled());
    connect(openProject, &QAction::enabledChanged, m_recent, &QWidget::setEnabled);
    panel->addWidget(m_recent);
    m_dropHint = label("welcomeDropHint");
    m_dropHint->setWordWrap(true);
    panel->addWidget(m_dropHint);

    m_example = new QPushButton(EditorTheme::icon(EditorTheme::Icon::Example), {}, this);
    m_example->setObjectName("tryExampleButton");
    connect(m_example, &QPushButton::clicked, this, &BlueprintWelcomePanel::exampleRequested);
    panel->addWidget(m_example);
    m_hint = label("welcomeHint");
    m_hint->setWordWrap(true);
    panel->addWidget(m_hint);
    retranslateUi();
    parent->installEventFilter(this);
    adaptToViewport();
}

QSize BlueprintWelcomePanel::sizeHint() const
{
    constexpr int width = 520;
    return {width, layout()->hasHeightForWidth() ? layout()->totalHeightForWidth(width)
                                                 : QFrame::sizeHint().height()};
}

void BlueprintWelcomePanel::setRecentProjects(const QStringList &directories)
{
    auto *menu = m_recent->menu();
    menu->setToolTipsVisible(true);
    menu->clear();
    for (const auto &directory : directories) {
        if (!QDir::isAbsolutePath(directory)) continue;
        const QString path = QDir::toNativeSeparators(directory);
        auto title = menu->fontMetrics().elidedText(path, Qt::ElideMiddle, 420);
        auto *entry = menu->addAction(title.replace('&', "&&"));
        entry->setToolTip(path);
        connect(entry, &QAction::triggered, this, [this, directory] {
            if (m_openButton->isEnabled()) emit projectDropped(directory);
        });
    }
    adaptToViewport();
    updateGeometry();
}

void BlueprintWelcomePanel::setExampleEnabled(bool enabled)
{
    m_example->setEnabled(enabled);
}

void BlueprintWelcomePanel::adaptToViewport()
{
    // Base the breakpoints on the viewport, not on our own height: hidden
    // hints must reappear when the viewport grows again.
    const auto available = parentWidget()->contentsRect().size();
    const bool narrow = available.width() < 360;
    const bool compact = narrow || available.height() < 420;
    const int margin = compact ? EditorTheme::SpaceMedium : EditorTheme::SpaceXLarge;
    layout()->setContentsMargins(margin, margin, margin, margin);
    layout()->setSpacing(compact ? EditorTheme::SpaceSmall : EditorTheme::SpaceMedium + EditorTheme::SpaceSmall);
    m_actions->setDirection(narrow ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    const int height = available.height() - (narrow ? m_example->sizeHint().height() + m_actions->spacing() : 0);
    m_title->setVisible(height >= 162 && available.width() >= 228);
    m_icon->setVisible(!compact && !m_icon->pixmap().isNull());
    m_recent->setVisible(!m_recent->menu()->isEmpty() && height >= 214);
    m_hint->setVisible(height >= 290);
    m_shortcuts->setVisible(!narrow && height >= 340);
    m_dropHint->setVisible(height >= 380);
}

bool BlueprintWelcomePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != parentWidget()) return false;
    const auto type = event->type();
    if (type == QEvent::Resize && !isHidden()) adaptToViewport();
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
    retranslateUi();
}

void BlueprintWelcomePanel::retranslateUi()
{
    m_title->setText(tr("Start a blueprint"));
    m_hint->setText(tr("Review and run sample code without an API key. Online generation and AI revisions are disabled in the example."));
    m_recent->setText(tr("Recent projects"));
    m_example->setText(tr("Try the offline example..."));
    m_example->setToolTip(m_hint->text());
    m_dropHint->setText(m_dropReady ? tr("Release to choose a node library and open the project.")
                                    : tr("Drop a project folder or blueprint.json here."));
}
