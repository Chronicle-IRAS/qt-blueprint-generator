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
        return QFileInfo(QDir(path).filePath("blueprint.json")).isFile() ? item.absoluteFilePath() : QString();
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
    if (!icon.isNull()) m_icon->setPixmap(icon.pixmap(QSize(36, 36), devicePixelRatioF()));
    heading->addWidget(m_icon);
    m_title = label("welcomeTitle");
    auto font = m_title->font();
    font.setBold(true);
    font.setPointSizeF(font.pointSizeF() + 5);
    m_title->setFont(font);
    heading->addWidget(m_title);
    heading->addStretch();
    panel->addLayout(heading);

    m_hint = label("welcomeHint");
    m_hint->setWordWrap(true);
    panel->addWidget(m_hint);
    m_example = new QPushButton(this);
    m_example->setObjectName("tryExampleButton");
    m_example->setProperty("role", "primary");
    connect(m_example, &QPushButton::clicked, this, &BlueprintWelcomePanel::exampleRequested);
    panel->addWidget(m_example);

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
    m_dropHint = label("welcomeDropHint");
    m_dropHint->setWordWrap(true);
    panel->addWidget(m_dropHint);
    retranslateUi();
    parent->installEventFilter(this);
    adaptToViewport();
}

QSize BlueprintWelcomePanel::sizeHint() const
{
    return {472, QFrame::sizeHint().height()};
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
    const bool narrow = available.width() < 340;
    const bool compact = narrow || available.height() < 340;
    const int margin = compact ? EditorTheme::SpaceMedium : EditorTheme::SpaceLarge + EditorTheme::SpaceMedium;
    layout()->setContentsMargins(margin, margin, margin, margin);
    layout()->setSpacing(compact ? EditorTheme::SpaceSmall : EditorTheme::SpaceMedium + EditorTheme::SpaceSmall);
    m_actions->setDirection(narrow ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    const int height = available.height() - (narrow ? m_example->sizeHint().height() + m_actions->spacing() : 0);
    m_title->setVisible(height >= 162 && available.width() >= 228);
    m_icon->setVisible(!compact && !m_icon->pixmap().isNull());
    m_hint->setVisible(height >= 270);
    m_shortcuts->setVisible(!narrow && height >= 210);
    m_dropHint->setVisible(height >= 240);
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
    m_hint->setText(tr("Explore four connected nodes and review sample code. No API key needed."));
    m_example->setText(tr("Try the offline example..."));
    m_dropHint->setText(m_dropReady ? tr("Release to choose a node library and open the project.")
                                    : tr("Drop a project folder or blueprint.json here."));
}
