#include "app/main_window.h"

#include "app/generation_progress_widget.h"
#include "app/p2g_style.h"
#include "app/p2g_workbench.h"
#include "app/project_paths.h"
#include "workspace/build_repair.h"
#include "workspace/runtime_launcher.h"

#include <QAction>
#include <QDir>
#include <QDockWidget>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

// Keep the original three-row directory viewport as the preferred initial size.
// The log, form and other pages all take the full height of a resized dock.
class OutputPages final : public QStackedWidget
{
public:
    using QStackedWidget::QStackedWidget;
    QSize sizeHint() const override { return count() ? widget(0)->sizeHint() : QSize(); }
};

class OutputDetail final : public QLabel
{
public:
    using QLabel::QLabel;

    void setMessage(const QString &message, Qt::TextElideMode mode, const QString &hint = {})
    {
        fullText = message;
        elideMode = mode;
        setAccessibleName(message);
        setToolTip(hint.isEmpty() ? message : hint);
        updateText();
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QLabel::resizeEvent(event);
        updateText();
    }

    void changeEvent(QEvent *event) override
    {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            updateText();
    }

private:
    void updateText()
    {
        const int width = qMax(0, contentsRect().width() - 2 * margin());
        setText(fontMetrics().elidedText(fullText, elideMode, width));
    }

    QString fullText;
    Qt::TextElideMode elideMode = Qt::ElideRight;
};

QToolButton *actionButton(QHBoxLayout *row, QAction *action)
{
    auto *button = new QToolButton;
    button->setDefaultAction(action);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setProperty("role", "tool");
    row->addWidget(button);
    if (!action->isVisible()) button->hide();
    QObject::connect(action, &QAction::visibleChanged, button, [action, button] {
        button->setVisible(action->isVisible());
    });
    return button;
}

} // namespace

class MainWindow::OutputPanel final : public QWidget
{
    enum Tab { Problems, Output, Generation, Build, Run, Folders, Count };

public:
    explicit OutputPanel(MainWindow &window) : QWidget(window.m_workbench), w(window)
    {
        auto *host = new QVBoxLayout(this);
        host->setContentsMargins(0, 0, 0, 0);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        bar = new QWidget(this);
        host->addWidget(bar);
        bar->setObjectName("p2gOutputBar");
        bar->setAttribute(Qt::WA_StyledBackground);
        bar->setProperty("role", "surface");
        auto *row = new QHBoxLayout(bar);
        row->setContentsMargins(8, 1, 8, 1);
        row->setSpacing(8);
        tabs = new QTabBar(bar);
        tabs->setObjectName("p2gOutputTabs");
        tabs->setDrawBase(false);
        tabs->setExpanding(false);
        tabs->setUsesScrollButtons(true);
        for (const auto icon : {P2GStyle::Icon::Warning, P2GStyle::Icon::Terminal, P2GStyle::Icon::Box,
                                P2GStyle::Icon::Build, P2GStyle::Icon::Play, P2GStyle::Icon::Folder})
            tabs->addTab(P2GStyle::icon(icon), {});
        tabs->setCurrentIndex(Output);
        row->addWidget(tabs);
        detail = new OutputDetail(bar);
        detail->setObjectName("p2gOutputDetail");
        detail->setProperty("role", "muted");
        detail->setTextFormat(Qt::PlainText);
        detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        row->addWidget(detail, 1);
        toggle = new QToolButton(bar);
        toggle->setObjectName("p2gOutputToggle");
        toggle->setProperty("role", "tool");
        actionButton(row, w.m_stopAction)->setObjectName("p2gStopRun");
        row->addWidget(toggle);

        buildPage = w.m_buildDock->widget();
        w.m_buildDock->setWidget(nullptr);
        pages = new OutputPages(w.m_buildDock);
        pages->addWidget(buildPage);
        createProblemsPage();
        createGenerationPage();
        createRunPage();
        w.m_buildDock->setWidget(pages);
        projectLabel = new QLabel;
        projectPath = new QLineEdit;
        projectPath->setObjectName("p2gProjectPath");
        projectPath->setReadOnly(true);
        projectLabel->setBuddy(projectPath);
        // Leave the three editable paths at the top of the compact form.
        w.m_buildForm->insertRow(3, projectLabel, projectPath);
        projectLabel->hide();
        projectPath->hide();

        const QSettings settings;
        bool valid = false;
        const int savedTab = settings.value("ui/p2gOutputTab").toInt(&valid);
        preferred = valid && savedTab >= Problems && savedTab < Count ? Tab(savedTab) : Output;
        expanded = settings.value("ui/p2gOutputExpanded", false).toBool();
        lastHeight = settings.value("ui/p2gOutputHeight", 0).toInt();

        connect(tabs, &QTabBar::currentChanged, this, [this](int index) {
            if (index >= 0) select(Tab(index));
        });
        connect(tabs, &QTabBar::tabBarClicked, this, [this](int index) {
            // Clicking the previously active tab also expands a folded panel.
            if (index == tabs->currentIndex() && w.m_buildDock->isHidden()) select(Tab(index));
        });
        connect(toggle, &QToolButton::clicked, this, [this] {
            if (w.m_buildDock->isHidden()) {
                select(current());
            } else {
                rememberHeight();
                preferred = current();
                expanded = false;
                w.m_buildDock->hide();
            }
        });
        w.m_buildDock->installEventFilter(this);
        connect(w.m_buildDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
            if (!visible && closeRequested) {
                preferred = current();
                expanded = false;
                closeRequested = false;
            }
            if (w.m_buildDock->isHidden() && w.m_buildDock->titleBarWidget() == bar)
                rememberHeight();
            scheduleBarPlacement();
            refreshBar();
        });
        connect(w.m_buildDock, &QDockWidget::topLevelChanged, this, &OutputPanel::scheduleBarPlacement);
        connect(w.m_buildDockAction, &QAction::enabledChanged, bar, &QWidget::setEnabled);
        connect(w.m_buildDockAction, &QAction::triggered, this, [this](bool visible) {
            if (!w.m_v2Mode) return;
            expanded = visible;
            preferred = current();
            if (!visible) rememberHeight();
        });
        connect(w.m_advancedBuild, &QPushButton::toggled, this, [this](bool show) {
            if (pages->currentWidget() != buildPage) return;
            if (!show && (current() == Build || current() == Folders)) mark(Output);
            else if (show && current() == Output) mark(Folders);
        });
        connect(w.m_buildDirectoryEdit, &QLineEdit::textChanged, this, [this] {
            if (current() == Build) refreshBar();
        });
        connect(w.m_advancedBuild, &QPushButton::clicked, this, [this] {
            if (w.m_v2Mode) preferred = current();
        });
        connect(&w, &MainWindow::v2LoadFinished, this, [this](bool ok) {
            if (!ok) return;
            projectLabel->show();
            projectPath->show();
            if (w.m_buildDock->isHidden()) {
                showTab(preferred, expanded);
            }
            refresh();
        });
        connect(w.m_runtime, &RuntimeLauncher::finished, this,
                [this](int code, bool crashed, bool stopped, const QString &error) {
            QString result = error;
            if (result.isEmpty()) {
                if (stopped) result = MainWindow::tr("Application stopped.\n");
                else if (crashed) result = MainWindow::tr("Application crashed.\n");
                else result = MainWindow::tr("Application exited with code %1.\n").arg(code);
            }
            runProblem = !stopped && (crashed || code || !error.isEmpty()) ? result.trimmed() : QString();
            runLog->appendPlainText(result.trimmed());
            refresh();
        });
        connect(w.m_buildService, &BuildService::finished, this, [this](const BuildResult &result) {
            if (result.success) clearProblem();
            refresh();
        });
        retranslate();
    }

    void detachDock()
    {
        // The dock can signal visibility changes while QMainWindow releases
        // its children, after MainWindow's project data has been destroyed.
        w.m_buildDock->removeEventFilter(this);
        QObject::disconnect(w.m_buildDock, nullptr, this, nullptr);
        if (w.m_buildDock->titleBarWidget() == bar) {
            w.m_buildDock->setTitleBarWidget(nullptr);
            bar->setParent(this);
        }
    }

    void reset()
    {
        preferred = Output;
        expanded = false;
        if (w.m_v2Mode) w.m_buildDock->hide();
        lastHeight = 0;
        showTab(Output, false);
        if (auto *splitter = qobject_cast<QSplitter *>(w.m_buildFormScroll->parentWidget()))
            splitter->setSizes({650, 350});
        QSettings settings;
        settings.remove("ui/buildFormWidthPercent");
        settings.remove("ui/p2gOutputExpanded");
        settings.remove("ui/p2gOutputTab");
        settings.remove("ui/p2gOutputHeight");
    }

    void save()
    {
        if (!w.m_v2Mode) return;
        if (!w.m_buildDock->isHidden()) rememberHeight();
        QSettings settings;
        settings.setValue("ui/p2gOutputExpanded", expanded);
        settings.setValue("ui/p2gOutputTab", int(preferred));
        settings.setValue("ui/p2gOutputHeight", lastHeight);
    }

    void showOutput(const QString &message, QLineEdit *field)
    {
        if (!message.isEmpty()) {
            clearProblem();
            problem = message.trimmed();
            if (field) {
                problemChanged = connect(field, &QLineEdit::textChanged, this, [this] {
                    clearProblem();
                    refresh();
                });
            }
        }
        if (pages->currentWidget() != buildPage)
            showTab(w.m_advancedBuild->isChecked() ? Folders : Output);
        else if (!deferUntilReturn())
            w.m_buildDock->show();
        refresh();
    }

    void generationChanged(bool show)
    {
        // The controller updates the display during a project change, before
        // the load signal. Clear the old traces before recording a new phase.
        if (projectEpoch != w.m_projectEpoch || workspace != w.m_workspacePathEdit->text()) {
            projectEpoch = w.m_projectEpoch;
            workspace = w.m_workspacePathEdit->text();
            clearProblem();
            generationLog->clear();
            runLog->clear();
            runProblem.clear();
            hadProgress = false;
            lastPhase = GenerationController::Phase::Idle;
        }
        const bool generating = w.m_generationController->state() == GenerationController::State::Generating;
        const bool newlyActive = show && (!hadProgress || (generating && !wasGenerating));
        const bool dismissed = hadProgress && !show && w.m_generationProgressDismissed;
        hadProgress = show;
        wasGenerating = generating;
        w.m_generationProgressDock->setVisible(show);
        const auto &state = w.m_generationProgress->state();
        if (show && state.phase != GenerationController::Phase::Idle
            && (lastPhase != state.phase || lastNode != state.nodeId)) {
            const auto entry = QTime::currentTime().toString("HH:mm:ss") + "  "
                + GenerationProgressWidget::phaseLabel(state.phase);
            generationLog->appendPlainText(state.nodeId.isEmpty() ? entry : entry + " · " + state.nodeId);
            lastPhase = state.phase;
            lastNode = state.nodeId;
        }
        // Display the first phase once. A user's later tab switch or fold must
        // survive subsequent phase, selection and permission updates.
        if (newlyActive) showTab(Generation);
        if (dismissed && current() == Generation)
            w.m_buildDock->hide();
        const bool running = w.m_runtime->isRunning();
        if (running || w.m_buildService->isRunning()) runProblem.clear();
        if (running && !wasRunning) {
            runLog->clear();
            showTab(Run);
        }
        wasRunning = running;
        refresh();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        // A floating window can close without triggering toggleViewAction.
        // Only persist that choice if the close actually hides the dock.
        if (watched == w.m_buildDock && event->type() == QEvent::Close) {
            closeRequested = true;
            QTimer::singleShot(0, this, [this] { closeRequested = false; });
        }
        return QWidget::eventFilter(watched, event);
    }

    void changeEvent(QEvent *event) override
    {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::LanguageChange) retranslate();
    }

private:
    Tab current() const { return Tab(tabs->currentIndex()); }

    void select(Tab tab)
    {
        preferred = tab;
        expanded = true;
        showTab(tab);
    }

    void mark(Tab tab)
    {
        const QSignalBlocker blocked(tabs);
        tabs->setCurrentIndex(tab);
        refreshBar();
    }

    void rememberHeight()
    {
        if (!w.m_buildDock->isFloating() && w.dockWidgetArea(w.m_buildDock) == Qt::BottomDockWidgetArea)
            lastHeight = w.m_buildDock->height();
    }

    void scheduleBarPlacement()
    {
        // Changing a floating dock's title can recreate its native window
        // and emit hide/show again. Wait until the transition has settled.
        if (barPlacementPending) return;
        barPlacementPending = true;
        QTimer::singleShot(0, this, [this] {
            auto *dock = w.m_buildDock;
            const bool useDockTitle = w.m_v2Mode && !dock->isHidden() && !dock->isFloating();
            if (useDockTitle && !dock->titleBarWidget()) {
                dock->setTitleBarWidget(bar);
                bar->show();
            } else if (!useDockTitle && dock->titleBarWidget() == bar) {
                dock->setTitleBarWidget(nullptr);
                layout()->addWidget(bar);
                bar->show();
            }
            barPlacementPending = false;
            refreshBar();
        });
    }

    bool deferUntilReturn()
    {
        // A background job may finish after the project's home page opened.
        if (!w.m_v2Mode || !w.m_homeVisible) return false;
        w.m_showOutputOnReturn = true;
        return true;
    }

    void showTab(Tab tab, bool reveal = true)
    {
        const bool opening = w.m_buildDock->isHidden();
        mark(tab);
        if (tab == Generation) {
            pages->setCurrentWidget(generationPage);
        } else if (tab == Run) {
            pages->setCurrentWidget(runPage);
        } else if (tab == Problems) {
            pages->setCurrentWidget(problemsPage);
        } else {
            pages->setCurrentWidget(buildPage);
            w.m_advancedBuild->setChecked(tab == Build || tab == Folders);
            if (tab == Folders) w.m_buildFormScroll->verticalScrollBar()->setValue(0);
            if (tab == Build) {
                QTimer::singleShot(0, this, [this] {
                    if (current() == Build && !w.m_buildFormScroll->isAncestorOf(w.focusWidget()))
                        w.m_buildFormScroll->ensureWidgetVisible(w.m_generatorEdit);
                });
            }
        }
        if (!reveal || deferUntilReturn()) return;
        w.m_buildDock->show();
        w.m_buildDock->raise();
        if (opening && lastHeight > 0 && !w.m_buildDock->isFloating()
            && w.dockWidgetArea(w.m_buildDock) == Qt::BottomDockWidgetArea) {
            const int height = qBound(120, lastHeight, qMax(120, w.height() * 3 / 5));
            w.resizeDocks({w.m_buildDock}, {height}, Qt::Vertical);
        }
        refresh();
    }

    void createProblemsPage()
    {
        problemsPage = new QWidget(pages);
        auto *layout = new QVBoxLayout(problemsPage);
        auto *actions = new QHBoxLayout;
        actionButton(actions, w.m_checkAction);
        diagnose = new QPushButton(problemsPage);
        diagnose->setObjectName("p2gDiagnoseBuild");
        connect(diagnose, &QPushButton::clicked, w.m_diagnoseBuild, &QPushButton::click);
        actions->addWidget(diagnose);
        actions->addStretch();
        layout->addLayout(actions);
        problems = new QPlainTextEdit(problemsPage);
        problems->setObjectName("p2gProblemsLog");
        problems->setReadOnly(true);
        layout->addWidget(problems, 1);
        pages->addWidget(problemsPage);
    }

    void createGenerationPage()
    {
        auto *scroll = new QScrollArea(pages);
        scroll->setObjectName("p2gGenerationScroll");
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *content = new QWidget;
        auto *layout = new QVBoxLayout(content);
        auto *actions = new QHBoxLayout;
        for (auto *action : {w.m_planAction, w.m_generateAction, w.m_resumeReviewAction,
                             w.m_reviewCompute, w.m_reviewResult})
            actionButton(actions, action);
        actions->addStretch();
        layout->addLayout(actions);
        generationGuidance = new QLabel(content);
        generationGuidance->setObjectName("p2gGenerationGuidance");
        generationGuidance->setWordWrap(true);
        generationGuidance->setTextFormat(Qt::PlainText);
        generationGuidance->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(generationGuidance);
        layout->addWidget(w.m_generationProgressDock);
        generationLog = new QPlainTextEdit(content);
        generationLog->setObjectName("p2gGenerationLog");
        generationLog->setReadOnly(true);
        generationLog->setMaximumBlockCount(500);
        layout->addWidget(generationLog, 1);
        scroll->setWidget(content);
        generationPage = scroll;
        pages->addWidget(generationPage);
    }

    void createRunPage()
    {
        runPage = new QWidget(pages);
        auto *layout = new QVBoxLayout(runPage);
        auto *actions = new QHBoxLayout;
        layout->addLayout(actions);
        buildAndRun = new QPushButton(runPage);
        buildAndRun->setObjectName("p2gBuildAndRun");
        connect(buildAndRun, &QPushButton::clicked, w.m_buildAndRunProjectButton, &QPushButton::click);
        actions->addWidget(buildAndRun);
        actionButton(actions, w.m_runAction)->setObjectName("p2gRun");
        runStatus = new QLabel(runPage);
        runStatus->setTextFormat(Qt::PlainText);
        runStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        actions->addWidget(runStatus, 1);
        runLog = new QPlainTextEdit(runPage);
        runLog->setObjectName("p2gRunLog");
        runLog->setReadOnly(true);
        runLog->setFont(w.m_buildLog->font());
        runLog->setMaximumBlockCount(w.m_buildLog->maximumBlockCount());
        layout->addWidget(runLog, 1);
        pages->addWidget(runPage);
        const auto append = [this](const QString &text) {
            auto *scroll = runLog->verticalScrollBar();
            const bool follow = scroll->value() == scroll->maximum() && !runLog->textCursor().hasSelection();
            QTextCursor tail(runLog->document());
            tail.movePosition(QTextCursor::End);
            tail.insertText(text);
            if (follow) scroll->setValue(scroll->maximum());
        };
        connect(w.m_runtime, &RuntimeLauncher::standardOutput, this, append);
        connect(w.m_runtime, &RuntimeLauncher::standardError, this, append);
    }

    void clearProblem()
    {
        QObject::disconnect(problemChanged);
        problem.clear();
    }

    void retranslate()
    {
        tabs->setTabText(Problems, QCoreApplication::translate("OutputPanel", "Problems"));
        tabs->setTabText(Output, QCoreApplication::translate("OutputPanel", "Output"));
        tabs->setTabText(Generation, QCoreApplication::translate("OutputPanel", "Generation"));
        tabs->setTabText(Build, QCoreApplication::translate("OutputPanel", "Build"));
        tabs->setTabText(Run, QCoreApplication::translate("OutputPanel", "Run"));
        tabs->setTabText(Folders, QCoreApplication::translate("OutputPanel", "Folders"));
        problems->setPlaceholderText(QCoreApplication::translate("OutputPanel", "No problems reported."));
        diagnose->setText(MainWindow::tr("Diagnose build…"));
        projectLabel->setText(QCoreApplication::translate("OutputPanel", "Blueprint project"));
        projectPath->setAccessibleName(projectLabel->text());
        generationLog->setAccessibleName(QCoreApplication::translate("OutputPanel", "Generation history"));
        runLog->setPlaceholderText(QCoreApplication::translate("OutputPanel", "Application output appears here."));
        refresh();
    }

    void refreshBar()
    {
        const bool folded = w.m_buildDock->isHidden();
        toggle->setIcon(P2GStyle::icon(folded ? P2GStyle::Icon::ChevronUp : P2GStyle::Icon::ChevronDown));
        toggle->setToolTip(folded ? QCoreApplication::translate("OutputPanel", "Expand panel")
                                  : QCoreApplication::translate("OutputPanel", "Collapse panel"));
        toggle->setAccessibleName(toggle->toolTip());
        if (!folded && current() == Folders) {
            detail->setMessage(QCoreApplication::translate("OutputPanel", "Project · %1").arg(projectPath->text()),
                               Qt::ElideMiddle);
        } else if (!folded && current() == Build) {
            detail->setMessage(QDir::toNativeSeparators(w.m_buildDirectoryEdit->text()), Qt::ElideMiddle);
        } else {
            detail->setMessage(w.m_generationStatus->text(), Qt::ElideRight, w.m_generationStatus->toolTip());
        }
    }

    void refresh()
    {
        if (projectDirectory != w.m_v2Directory) {
            projectDirectory = w.m_v2Directory;
            const auto root = ProjectPaths::managedRoot(projectDirectory);
            const auto path = QDir::toNativeSeparators(root.isEmpty() ? projectDirectory : root);
            projectPath->setText(path);
            projectPath->setToolTip(path);
        }
        buildAndRun->setText(w.m_buildAndRunProjectButton->text());
        buildAndRun->setToolTip(w.m_buildAndRunProjectButton->toolTip());
        buildAndRun->setEnabled(w.m_buildAndRunProjectButton->isEnabled());
        const auto executable = w.m_runtime->executablePath();
        runStatus->setText(executable.isEmpty() ? w.m_runAction->toolTip() : QDir::toNativeSeparators(executable));
        runStatus->setToolTip(runStatus->text());
        QStringList entries;
        if (w.m_v2CompileState == V2CompileState::Failed) {
            entries << w.compileHint();
            if (!w.m_v2CompileError.isEmpty()) entries << w.m_v2CompileError;
        }
        if (!w.m_v2EditorError.isEmpty()) entries << w.m_v2EditorError;
        if (!w.m_v2LastGenerationError.isEmpty()) entries << w.m_v2LastGenerationError;
        if (w.m_generationUiPhase == GenerationController::Phase::Failed)
            entries << w.m_generationProgressDetail;
        if (!problem.isEmpty()) entries << problem;
        if (w.m_failedBuild) {
            for (const auto &issue : w.m_failedBuild->issues)
                entries << issue.title() + " · " + issue.advice() + '\n' + issue.diagnostic;
        }
        if (!w.m_runtime->unavailableReason().isEmpty()) entries << w.m_runtime->unavailableReason();
        if (!runProblem.isEmpty()) entries << runProblem.trimmed();
        entries.removeAll(QString());
        entries.removeDuplicates();
        const auto text = entries.join(QStringLiteral("\n\n"));
        if (problems->toPlainText() != text) {
            problems->setPlainText(text);
            tabs->setTabIcon(Problems, P2GStyle::icon(P2GStyle::Icon::Warning,
                text.isEmpty() ? P2GStyle::Tone::Normal : P2GStyle::Tone::Accent));
        }
        diagnose->setVisible(bool(w.m_failedBuild));
        diagnose->setEnabled(w.m_diagnoseBuild->isEnabled());
        generationGuidance->setText(w.m_generationStatus->text() + '\n' + w.m_nextStep->text());
        generationGuidance->setVisible(!hadProgress);
        refreshBar();
    }

    MainWindow &w;
    QWidget *bar;
    QTabBar *tabs;
    QLabel *projectLabel;
    QLineEdit *projectPath;
    QString projectDirectory;
    QString workspace;
    quint64 projectEpoch = 0;
    QToolButton *toggle;
    OutputDetail *detail;
    OutputPages *pages;
    QWidget *buildPage;
    QWidget *problemsPage;
    QPlainTextEdit *problems;
    QPushButton *diagnose;
    QWidget *generationPage;
    QLabel *generationGuidance;
    QPlainTextEdit *generationLog;
    GenerationController::Phase lastPhase = GenerationController::Phase::Idle;
    QString lastNode;
    QWidget *runPage;
    QPushButton *buildAndRun;
    QLabel *runStatus;
    QPlainTextEdit *runLog;
    bool wasRunning = false;
    QString problem;
    QString runProblem;
    QMetaObject::Connection problemChanged;
    Tab preferred = Output;
    bool expanded = false;
    bool closeRequested = false;
    bool barPlacementPending = false;
    bool hadProgress = false;
    bool wasGenerating = false;
    int lastHeight = 0;
};

void MainWindow::setupOutputPanel()
{
    m_outputPanel = new OutputPanel(*this);
    m_workbench->setOutputBar(m_outputPanel);
}

void MainWindow::shutdownOutputPanel()
{
    if (!m_outputPanel) return;
    m_outputPanel->detachDock();
    m_workbench->setOutputBar(nullptr);
    delete m_outputPanel;
    m_outputPanel = nullptr;
}

void MainWindow::updateOutputGeneration(bool show)
{
    if (m_outputPanel) m_outputPanel->generationChanged(show);
}

void MainWindow::showBuildOutput(const QString &problem, QLineEdit *field)
{
    if (m_outputPanel) m_outputPanel->showOutput(problem, field);
}

void MainWindow::resetOutputLayout()
{
    m_showOutputOnReturn = false;
    if (m_outputPanel) m_outputPanel->reset();
}

void MainWindow::saveOutputLayout()
{
    if (m_outputPanel) m_outputPanel->save();
}
