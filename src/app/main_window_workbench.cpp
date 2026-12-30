#include "app/main_window.h"

#include "app/blueprint_v2_view.h"
#include "app/blueprint_welcome_panel.h"
#include "app/candidate_review_dialog.h"
#include "app/editor_chrome.h"
#include "app/p2g_chat.h"
#include "app/p2g_style.h"
#include "app/p2g_workbench.h"

#include <QActionGroup>
#include <QDockWidget>
#include <QLineEdit>
#include <QMenu>
#include <QScopedValueRollback>
#include <QToolBar>

void MainWindow::setupWorkbench()
{
    setObjectName(QStringLiteral("p2gMainWindow"));
    m_homeAction = new QAction(P2GStyle::icon(P2GStyle::Icon::Home), tr("Home"), this);
    m_homeAction->setObjectName(QStringLiteral("homeAction"));
    m_homeAction->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Home));
    m_fileMenu->insertAction(m_newV2Action, m_homeAction);
    connect(m_homeAction, &QAction::triggered, this, [this] { setWorkbenchHome(true); });
    connect(m_welcome, &BlueprintWelcomePanel::returnRequested, this, [this] {
        if (!m_v2Mode || !m_openV2Action->isEnabled()) return;
        setWorkbenchHome(false);
        // Tooltips depend on the enabled project actions, including when the
        // language was changed while those actions were disabled at home.
        updateGenerationUi();
    });
    connect(m_welcome, &BlueprintWelcomePanel::draftRequested, this, &MainWindow::startHomeDraft);
    connect(m_welcome, &BlueprintWelcomePanel::settingsRequested, m_aiSettingsAction, &QAction::trigger);
    connect(m_welcome, &BlueprintWelcomePanel::themeToggleRequested, this, [this] {
        (m_darkThemeAction->isChecked() ? m_lightThemeAction : m_darkThemeAction)->trigger();
    });

    // Hiding the toolbar alone leaves menu shortcuts such as Save and F5
    // bound to the project underneath a reopened home page.
    m_projectActions = new QActionGroup(this);
    m_projectActions->setExclusive(false);
    for (auto *action : {m_saveProjectAction, m_saveProjectAsAction, m_saveV2LayoutAction,
                         m_checkAction, m_prepareOutputAction, m_projectHistoryAction, m_relocateLibraryAction,
                         m_menuUndoAction, m_menuRedoAction, m_suggestBlueprintAction, m_planAction,
                         m_generateAction, m_resumeReviewAction, m_reviewCompute, m_reviewResult,
                         m_runAction, m_toolbarBuildAction, m_toolbarExportAction, m_workspaceDockAction,
                         m_buildDockAction, m_resetLayoutAction})
        m_projectActions->addAction(action);

    for (auto *field : {m_workspacePathEdit, m_buildDirectoryEdit, m_exportTargetEdit, m_deployTargetEdit})
        connect(field, &QLineEdit::textChanged, this, &MainWindow::updateOutputPathHints);
    updateOutputPathHints();
    setupChat();
    m_workbench = new P2GWorkbench(m_v2View, m_chat, m_v2View->takePropertiesPanel(), this);
    setCentralWidget(m_workbench);
    m_workbench->setActions({m_newV2Action, m_openV2Action, m_projectHistoryAction, m_aiSettingsAction,
                             m_runAction, m_saveProjectAction, m_homeAction, m_buildDockAction});
    m_workbench->setRecentProjects(EditorChrome::recentDirectories());
    connect(m_workbench, &P2GWorkbench::recentProjectRequested, this, &MainWindow::openRecentV2Project);
    connect(m_workbench, &P2GWorkbench::nodeLibraryRequested, m_v2View, &BlueprintV2View::toggleNodeLibrary);
    connect(m_workbench, &P2GWorkbench::templatesRequested, this, [this] { m_v2View->openTemplateLibrary(); });
    setWorkbenchHome(true);
}

void MainWindow::updateOutputPathHints()
{
    for (auto *field : {m_workspacePathEdit, m_buildDirectoryEdit, m_exportTargetEdit, m_deployTargetEdit}) {
        QStringList lines;
        if (field == m_workspacePathEdit) lines << tr("Workspace root containing generated-project");
        if (!field->text().isEmpty()) lines << QDir::toNativeSeparators(field->text());
        field->setToolTip(lines.join(QLatin1Char('\n')));
    }
}

void MainWindow::setWorkbenchHome(bool visible)
{
    if (m_homeVisible == visible) return;
    const QScopedValueRollback<bool> suppress(m_suppressV2LayoutDirty, true);
    m_homeVisible = visible;
    updateNextStepVisibility();
    m_welcome->setReturnAvailable(m_v2Mode);

    // At startup the welcome page also receives drops on the empty viewport.
    // A live document must be covered as a whole, including its canvas tools.
    if (visible && m_v2Mode) {
        m_showOutputOnReturn = !m_buildDock->isHidden();
        m_showWorkspaceOnReturn = !m_workspaceDock->isHidden();
        m_buildDock->hide();
        m_workspaceDock->hide();
    }
    m_projectActions->setEnabled(!visible || !m_v2Mode);
    m_blueprintToolbar->setVisible(!visible);
    m_workbench->setHomeVisible(visible, visible && m_v2Mode ? m_welcome : nullptr);
    m_welcome->setVisible(visible);
    if (visible) {
        m_welcome->focusPrompt();
    } else {
        if (m_showOutputOnReturn) m_buildDock->show();
        if (m_showWorkspaceOnReturn) m_workspaceDock->show();
        m_showOutputOnReturn = m_showWorkspaceOnReturn = false;
    }
    m_homeAction->setEnabled(!visible);
}

void MainWindow::finishHomeDraft(const QString &prompt, const QString &summary, bool useAi)
{
    m_workbench->setMode(P2GWorkbench::Mode::Split);
    m_chat->recordDraft(prompt, summary, useAi);
    m_welcome->setPrompt({});
    m_welcome->setUseAi(false);
}

void MainWindow::showWorkbenchReview()
{
    if (!m_reviewDialog) return;
    if (m_reviewDialog->isWindow()) {
        m_reviewDialog->show();
    } else {
        // Only the mounted page owns editing shortcuts. Undo on a comment
        // must never operate on the canvas behind it.
        m_projectActions->setEnabled(false);
        m_workbench->showReview(m_reviewDialog);
    }
}
