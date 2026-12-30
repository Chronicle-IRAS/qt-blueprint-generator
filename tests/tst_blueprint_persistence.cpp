#include "app/project_paths.h"
#include "app/workflow_guidance.h"
#include "ai/ai_credential_store.h"
#include <QProcessEnvironment>
#include <QUuid>
#include "editor_fixture.h"
#include "app/candidate_review_dialog.h"
#include "app/editor_example.h"
#include "app/blueprint_v2_project_dialog.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "generation/workspace_io.h"
#include "app/workspace_browser_widget.h"
#include <QAction>
#include <QCheckBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>

namespace {
bool reopenExample(MainWindow &window, const QString &directory)
{
    window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
    QSignalSpy loaded(&window, &MainWindow::v2LoadFinished);
    QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
    window.openV2Project(directory, QFileInfo(directory).absoluteDir().filePath("trust.json"));
    return (!loaded.isEmpty() || loaded.wait(30000)) && loaded.first().first().toBool()
        && (!compiled.isEmpty() || compiled.wait(30000)) && compiled.first().first().toBool();
}

void checkInitialCanvas(MainWindow &window)
{
    QCoreApplication::processEvents();
    auto *view = window.v2View()->graphicsView();
    const auto viewport = view->viewport()->rect();
    int count = 0;
    for (auto *item : view->scene()->items()) {
        if (!item->data(0).isValid()) continue;
        ++count;
        const auto node = view->mapFromScene(item->sceneBoundingRect()).boundingRect();
        QVERIFY2(viewport.contains(node), qPrintable(QString("Node %1 at %2,%3 size %4x%5 exceeds %6x%7")
            .arg(item->data(0).toInt()).arg(node.x()).arg(node.y()).arg(node.width()).arg(node.height())
            .arg(viewport.width()).arg(viewport.height())));
    }
    QCOMPARE(count, 4);
    QVERIFY(!window.isV2LayoutModified());
}

Qt::DropAction dropOnCanvas(QWidget *viewport, const QMimeData &data, Qt::DropActions actions)
{
    const auto point = viewport->rect().center();
    QDragEnterEvent enter(point, actions, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &enter);
    if (!enter.isAccepted()) return Qt::IgnoreAction;
    QDropEvent drop(point, actions, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &drop);
    return drop.isAccepted() ? drop.dropAction() : Qt::IgnoreAction;
}

class WorkspaceClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    void generate(const AiRequest &request) override
    {
        emit responseReady(request.requestId, R"({"nodeId":"compute","summary":"done","files":[{"path":"src/modules/compute/implementation/worker.cpp","content":"// candidate"}]})");
    }
};

class CountingClient final : public IAiClient
{
public:
    CountingClient(int &requests, QObject *parent) : IAiClient(parent), m_requests(requests) {}
    void generate(const AiRequest &) override { ++m_requests; }
private:
    int &m_requests;
};

void checkOfflineGeneration(MainWindow &window, const int &requests)
{
    QVERIFY(EditorFixture::selectNode(window, 1));
    auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
    QVERIFY(generate && !generate->isEnabled());
    QVERIFY(!window.findChild<QAction *>("generationPlanAction")->isEnabled());
    QVERIFY(!window.isV2GenerationAvailable());
    // Simulate a stale enabled action so the handler must check independently.
    generate->setEnabled(true);
    generate->trigger();
    generate->setEnabled(false);
    QCOMPARE(requests, 0);
}
} // namespace

class BlueprintPersistenceTest : public QObject
{
    Q_OBJECT
    Q_INVOKABLE void captureDirectory(const QUrl &url) { m_openedDirectories.append(url); }
private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("BlueprintPersistenceTests"));
        QCoreApplication::setApplicationName(QStringLiteral("Persistence"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }
    void init() { QSettings().clear(); }
    void startupAndGlobalShortcuts()
    {
        MainWindow w;
        w.show();
        QVERIFY(!w.isV2Mode());
        QVERIFY(w.v2View() && w.v2View()->isVisible());
        QVERIFY(w.projectDirectory().isEmpty());
        QVERIFY(!w.isModified());
        const auto actions = w.findChildren<QAction *>();
        const QMap<QString, QKeySequence> bindings{
            {"newV2ProjectAction", QKeySequence("Ctrl+N")},
            {"openV2ProjectAction", QKeySequence("Ctrl+O")},
            {"saveProjectAction", QKeySequence("Ctrl+S")},
            {"saveProjectAsAction", QKeySequence("Ctrl+Shift+S")},
            {"menuUndoAction", QKeySequence("Ctrl+Z")},
            {"menuRedoAction", QKeySequence("Ctrl+Y")}};
        for (auto it = bindings.cbegin(); it != bindings.cend(); ++it) {
            auto *action = w.findChild<QAction *>(it.key());
            QVERIFY2(action, qPrintable(it.key()));
            QVERIFY(action->shortcuts().contains(it.value()));
            for (auto *other : actions)
                if (other != action && other->shortcutContext() == Qt::WindowShortcut)
                    QVERIFY2(!other->shortcuts().contains(it.value()), qPrintable(other->objectName()));
        }
        for (auto id : {"generateLegacyModuleAction", "returnSchema1Action", "newProjectAction", "openProjectAction"})
            QVERIFY(!w.findChild<QAction *>(id));
        QVERIFY(!w.findChild<QAction *>("saveProjectAction")->isEnabled());
        QVERIFY(!w.findChild<QAction *>("saveProjectAsAction")->isEnabled());
    }

    void welcomeAndBuildOptions()
    {
        MainWindow w;
        w.show();
        auto *welcome = w.findChild<QWidget *>("welcomePanel");
        auto *viewport = w.v2View()->graphicsView()->viewport();
        auto *toolbar = w.findChild<QToolBar *>("blueprintToolbar");
        auto *build = w.findChild<QAction *>("buildExportDockAction");
        QVERIFY(welcome && toolbar && build);
        const auto centered = [&] {
            return welcome->isVisible()
                && (welcome->geometry().center() - viewport->rect().center()).manhattanLength() <= 2;
        };
        QTRY_VERIFY(centered());
        QVERIFY(!toolbar->isVisible());
        QVERIFY(!w.findChild<QWidget *>("v2Properties")->isVisible());
        QVERIFY(!w.findChild<QPushButton *>("v2EditValuesButton")->isVisible());
        auto *example = w.findChild<QPushButton *>("tryExampleButton");
        QVERIFY(example && example->isVisible());
        for (auto id : {"newV2ProjectAction", "openV2ProjectAction"}) {
            auto *button = w.findChild<QPushButton *>(QString::fromLatin1(id) + "Button");
            QVERIFY(button && button->isVisible() && button->isEnabled());
            QCOMPARE(button->text(), w.findChild<QAction *>(id)->text());
        }
        QVERIFY(w.setLanguage("en"));
        const auto english = example->text();
        QVERIFY(w.setLanguage("zh_CN"));
        QVERIFY(!example->text().isEmpty() && example->text() != english);
        w.setTheme(EditorTheme::Theme::Dark);
        QTRY_VERIFY(centered());
        build->trigger();
        QTRY_VERIFY(toolbar->isVisible() && centered());
        w.setTheme(EditorTheme::Theme::Light);
        auto *advanced = w.findChild<QPushButton *>("advancedBuildButton");
        auto *cmake = w.findChild<QLineEdit *>("cmakeExecutableEdit");
        auto *args = w.findChild<QLineEdit *>("cmakeConfigureArgumentsEdit");
        QVERIFY(advanced && cmake && args);
        QVERIFY(!cmake->isVisible() && !args->isVisible());
        advanced->click();
        QVERIFY(cmake->isVisible() && args->isVisible());
        args->setText("-DCMAKE_BUILD_TYPE=Debug");
        advanced->click();
        QVERIFY(!cmake->isVisible() && !args->isVisible());
        QCOMPARE(args->text(), "-DCMAKE_BUILD_TYPE=Debug");
    }

    void welcomeDropSuggestsOnlyLocalProjects()
    {
        QTemporaryDir project, empty;
        QVERIFY(project.isValid() && empty.isValid());
        const auto file = project.filePath("blueprint.json");
        QVERIFY(QFile::copy(EditorFixture::path("blueprint.json"), file));
        const auto original = EditorFixture::read(file);
        MainWindow w;
        w.show();
        auto *viewport = w.v2View()->graphicsView()->viewport();
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        int dialogs = 0;
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, &w, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            const auto cancel = qScopeGuard([dialog] { dialog->reject(); });
            ++dialogs;
            QCOMPARE(dialog->objectName(), QStringLiteral("openV2ProjectDialog"));
            auto *directory = dialog->findChild<QLineEdit *>("v2ProjectDirectoryEdit");
            auto *bundle = dialog->findChild<QLineEdit *>("v2TrustedBundleEdit");
            auto *builtIn = dialog->findChild<QCheckBox *>("useBuiltInLibrary");
            QVERIFY(directory && bundle && builtIn);
            QCOMPARE(directory->text(), project.path());
            QVERIFY(bundle->text().isEmpty() && !builtIn->isChecked());
        });
        dismiss.start(10);
        const auto drop = [viewport](const QList<QUrl> &urls, Qt::DropActions actions = Qt::CopyAction) {
            QMimeData data;
            data.setUrls(urls);
            return dropOnCanvas(viewport, data, actions);
        };
        const auto folder = QUrl::fromLocalFile(project.path());
        const auto blueprint = QUrl::fromLocalFile(file);
        QCOMPARE(drop({QUrl::fromLocalFile(EditorFixture::path("trust.json"))}), Qt::IgnoreAction);
        QCOMPARE(drop({QUrl::fromLocalFile(empty.path())}), Qt::IgnoreAction);
        QCOMPARE(drop({folder, blueprint}), Qt::IgnoreAction);
        QCOMPARE(drop({QUrl("https://example.invalid/blueprint.json")}), Qt::IgnoreAction);
        QCOMPARE(drop({blueprint}, Qt::MoveAction), Qt::IgnoreAction);
        QCoreApplication::processEvents();
        QCOMPARE(dialogs, 0);
        for (const auto &url : {folder, blueprint}) {
            const int before = dialogs;
            QCOMPARE(drop({url}, Qt::CopyAction | Qt::MoveAction), Qt::CopyAction);
            QCOMPARE(dialogs, before); // Leave the drag loop before showing a modal dialog.
            QTRY_COMPARE_WITH_TIMEOUT(dialogs, before + 1, 3000);
        }
        dismiss.stop();
        QVERIFY(loaded.isEmpty() && !w.isV2Mode() && w.projectDirectory().isEmpty());
        QCOMPARE(EditorFixture::read(file), original);
        QCOMPARE(QDir(project.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
                 QStringList{"blueprint.json"});

        // The Reader compiles the project and loads the node catalog independently.
        // A successful compile alone does not make a node type draggable.
        QSignalSpy catalog(&w, &MainWindow::v2CatalogFinished);
        QVERIFY(EditorFixture::open(w, project.path()));
        QTRY_COMPARE_WITH_TIMEOUT(catalog.size(), 1, 30000);
        QVERIFY(catalog.first().first().toBool());
        QVERIFY(!w.findChild<QWidget *>("welcomePanel")->isVisible());
        QVERIFY(w.findChild<QToolBar *>("blueprintToolbar")->isVisible());
        QVERIFY(w.findChild<QWidget *>("v2Properties")->isVisible());
        QVERIFY(w.findChild<QPushButton *>("v2EditValuesButton")->isVisible());
        QSignalSpy edits(w.v2View(), &BlueprintV2View::topologyRequested);
        QMimeData node;
        node.setData(QString::fromLatin1(BlueprintV2CanvasHelpers::NodeTypeMimeType), "org.blueprint.qt/logic-module");
        QCOMPARE(dropOnCanvas(viewport, node, Qt::CopyAction), Qt::CopyAction);
        QCOMPARE(edits.size(), 1);
        QCOMPARE(edits.first().first().toJsonArray().first().toObject()["kind"].toString(), QStringLiteral("add-node"));
    }

    void openingAndCheckingKeepsCanvasInView()
    {
        QTemporaryDir project;
        MainWindow window;
        window.resize(1150, 740);
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        checkInitialCanvas(window);
        auto *dock = window.findChild<QDockWidget *>("buildExportDock");
        auto *toolbar = window.findChild<QToolBar *>("blueprintToolbar");
        auto *toggle = window.findChild<QAction *>("buildExportDockAction");
        QVERIFY(dock && !dock->isVisible() && toolbar && toggle);
        QVERIFY(toolbar->widgetForAction(toggle) && toggle->isEnabled());
        toggle->trigger();
        QTRY_VERIFY(dock->isVisible());
        toggle->trigger();
        QTRY_VERIFY(!dock->isVisible());
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.findChild<QAction *>("saveAndCheckAction")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        QVERIFY(!dock->isVisible());
        checkInitialCanvas(window);
        window.findChild<QLineEdit *>("exportTargetEdit")->clear();
        window.findChild<QAction *>("toolbarExportAction")->trigger();
        QTRY_VERIFY(dock->isVisible());
    }

    void createDistinctOutputsAndCheckWithoutEditing()
    {
        QTemporaryDir parent, project;
        MainWindow window;
        window.show();
        auto *check = window.findChild<QAction *>("saveAndCheckAction");
        QVERIFY(check && !check->isEnabled());
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(check->isEnabled());
        QCOMPARE(check->shortcut(), QKeySequence(Qt::Key_F5));
        const auto source = EditorFixture::read(project.filePath("blueprint.json"));
        QVERIFY(!window.createOutputFolders(project.path()));
        QCOMPARE(QDir(project.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
                 QStringList{"blueprint.json"});
        QVERIFY(window.createOutputFolders(parent.path()));
        const auto field = [&](const char *name) { return window.findChild<QLineEdit *>(name)->text(); };
        QDir root(QFileInfo(field("workspacePathEdit")).absolutePath());
        QCOMPARE(QFileInfo(root.path()).absolutePath(), parent.path());
        QCOMPARE(field("workspacePathEdit"), root.filePath("workspace"));
        QCOMPARE(field("buildDirectoryEdit"), root.filePath("build"));
        QCOMPARE(field("exportTargetEdit"), root.filePath("export"));
        QVERIFY(!window.createOutputFolders(root.path()));
        for (const auto &name : {"workspace", "build", "export"}) {
            QVERIFY(QDir(root.filePath(name)).exists());
            QVERIFY(!window.createOutputFolders(root.filePath(name)));
            QVERIFY(QDir(root.filePath(name)).isEmpty());
        }
        QVERIFY(root.mkpath("build/intermediate/objects"));
        const auto nested = root.filePath("build/intermediate/objects");
        QVERIFY(!window.createOutputFolders(nested));
        QVERIFY(QDir(nested).isEmpty());
        QCOMPARE(field("workspacePathEdit"), root.filePath("workspace"));
        QCOMPARE(field("buildDirectoryEdit"), root.filePath("build"));
        QCOMPARE(field("exportTargetEdit"), root.filePath("export"));
        QVERIFY(window.createOutputFolders(parent.path()));
        QVERIFY(root.filePath("workspace") != field("workspacePathEdit"));
        QVERIFY(root.exists("workspace"));
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        check->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        QCOMPARE(EditorFixture::read(project.filePath("blueprint.json")), source);
        QVERIFY(!window.findChild<QAction *>("runGeneratedAction")->isEnabled());
        auto *status = window.findChild<QLabel *>("v2OperationStatus");
        QVERIFY(status && status->text().contains("Check passed"));
        QFile changed(project.filePath("blueprint.json"));
        QVERIFY(changed.open(QIODevice::Append));
        QCOMPARE(changed.write("\n"), 1);
        changed.close();
        check->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 2, 30000);
        QVERIFY(!compiled.last().first().toBool());
        QVERIFY(status->text().contains("Check failed"));
    }

    void projectFoldersAreExclusiveAndOnlyEmptyOwnedFoldersAreRemoved()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        const auto name = QStringLiteral("中文 工程");
        QString error;
        for (const auto &bad : QStringList{"", " ", "a/b", "..", "NUL", "bad?", "name."})
            QVERIFY(!ProjectPaths::check(parent.path(), bad).isEmpty());
        {
            ProjectPaths first, second;
            QVERIFY2(first.create(parent.path(), name, &error), qPrintable(error));
            QVERIFY(!second.create(parent.path(), name, &error));
            QVERIFY(ProjectPaths::check(parent.path(), name + "2").isEmpty());
        }
        QVERIFY(!QFileInfo::exists(parent.filePath(name)));
        {
            ProjectPaths retry;
            QVERIFY(retry.create(parent.path(), name, &error));
            QFile keep(QDir(retry.blueprint()).filePath(".keep"));
            QVERIFY(keep.open(QIODevice::NewOnly | QIODevice::WriteOnly));
            QCOMPARE(keep.write("keep"), 4);
        }
        QCOMPARE(EditorFixture::read(parent.filePath(name + "/blueprint/.keep")), QByteArray("keep"));
    }

    void cancelledAndFailedProjectSwitchPreserveDraft()
    {
        QTemporaryDir project, parent;
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(EditorFixture::removeEdge(window));
        const auto draft = window.v2AcceptedSourceText();
        QVERIFY(window.findChild<QAction *>("buildExportDockAction")->isEnabled());
        QVERIFY(window.findChild<QPushButton *>("copyProjectPathButton")->isEnabled());
        QVERIFY(!window.findChild<QAction *>("toolbarBuildAction")->isEnabled());
        QVERIFY(!window.findChild<QAction *>("toolbarExportAction")->isEnabled());
        QTimer::singleShot(0, &window, [&] {
            window.findChild<QPushButton *>("cancelBlueprintChangesButton")->click();
        });
        window.openOfflineExample(parent.path());
        QVERIFY(QDir(parent.path()).isEmpty());
        QCOMPARE(window.v2AcceptedSourceText(), draft);

        QFile file(project.filePath("blueprint.json"));
        QVERIFY(file.open(QIODevice::Append));
        QCOMPARE(file.write(" "), 1);
        file.close();
        QSignalSpy created(&window, &MainWindow::v2CreateFinished);
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<BlueprintV2ProjectDialog *>();
            QVERIFY(dialog);
            auto dismiss = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            dialog->findChild<QLineEdit *>("v2ProjectNameEdit")->setText("NewExample");
            dialog->findChild<QLineEdit *>("v2ProjectDirectoryEdit")->setText(parent.path());
            auto *button = dialog->findChild<QPushButton *>("v2ProjectDialogAcceptButton");
            QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), 25000);
            QTimer::singleShot(0, &window, [&] {
                window.findChild<QPushButton *>("saveBlueprintChangesButton")->click();
            });
            button->click();
        });
        window.findChild<QAction *>("newV2ProjectAction")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(created.size(), 1, 30000);
        QVERIFY(!created.first().first().toBool());
        QCOMPARE(window.v2AcceptedSourceText(), draft);
        QVERIFY(window.isModified());
        QVERIFY(QDir(parent.path()).isEmpty());
    }

    void newProjectProtectsStandaloneSourceDraft_data()
    {
        QTest::addColumn<int>("choice");
        QTest::addColumn<bool>("occupyTarget");
        QTest::addColumn<bool>("editWhileCreating");
        QTest::newRow("cancel") << int(QMessageBox::RejectRole) << false << false;
        QTest::newRow("creation-failed") << int(QMessageBox::DestructiveRole) << true << false;
        QTest::newRow("newer-edit") << int(QMessageBox::DestructiveRole) << false << true;
        QTest::newRow("discard") << int(QMessageBox::DestructiveRole) << false << false;
        QTest::newRow("save") << int(QMessageBox::AcceptRole) << false << false;
    }

    void newProjectProtectsStandaloneSourceDraft()
    {
        QFETCH(int, choice);
        QFETCH(bool, occupyTarget);
        QFETCH(bool, editWhileCreating);
        QTemporaryDir workspace, parent;
        QVERIFY(workspace.isValid() && parent.isValid());
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan && ProjectScaffolder::createRuntime(plan->document, workspace.path()));
        QFile source(workspace.filePath("generated-project/src/user.cpp"));
        const QByteArray original("// original\n");
        QVERIFY(source.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QCOMPARE(source.write(original), original.size());
        source.close();
        const QDir target(parent.filePath("Next/blueprint"));
        QVERIFY(QDir().mkpath(target.path()));

        MainWindow window;
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
        QVERIFY(browser && browser->setWorkspacePath(workspace.path()));
        browser->openFile("src/user.cpp");
        auto *editor = window.findChild<QPlainTextEdit *>("workspacePreview");
        QVERIFY(editor && !editor->isReadOnly());
        editor->insertPlainText("// draft ");
        const auto draft = editor->toPlainText();
        QVERIFY(browser->hasUnsavedChanges());

        int prompts = 0;
        QTimer answer;
        connect(&answer, &QTimer::timeout, &window, [&] {
            auto *box = browser->findChild<QMessageBox *>();
            if (!box || !box->isVisible()) return;
            if (++prompts != 1) { box->reject(); return; }
            // A different writer can occupy the approved target while the prompt is open.
            if (occupyTarget) QVERIFY(QFile::copy(source.fileName(), target.filePath("other.cpp")));
            for (auto *button : box->buttons()) {
                if (box->buttonRole(button) == choice) {
                    button->click();
                    return;
                }
            }
            box->reject();
        });
        answer.start(5);
        QSignalSpy created(&window, &MainWindow::v2CreateFinished);
        const auto trust = QJsonDocument::fromJson(EditorFixture::read(EditorFixture::path("trust.json"))).object();
        window.createV2Project(target.path(), "next", "Next", "org.blueprint.qt/widgets", trust);
        if (editWhileCreating) editor->insertPlainText("newer ");
        const auto latest = editor->toPlainText();
        QTRY_COMPARE_WITH_TIMEOUT(created.size(), 1, 30000);
        QCOMPARE(prompts, 1);
        const bool written = choice != QMessageBox::RejectRole && !occupyTarget;
        const bool switched = written && !editWhileCreating;
        QCOMPARE(created.first().first().toBool(), switched);
        QCOMPARE(window.isV2Mode(), switched);
        QCOMPARE(target.exists("blueprint.json"), written);
        QCOMPARE(EditorFixture::read(source.fileName()), choice == QMessageBox::AcceptRole ? draft.toUtf8() : original);
        QCOMPARE(browser->hasUnsavedChanges(), !switched);
        if (!switched) {
            QCOMPARE(editor->toPlainText(), editWhileCreating ? latest : draft);
            if (occupyTarget) {
                QCOMPARE(EditorFixture::read(target.filePath("other.cpp")), original);
                editor->undo();
                QCOMPARE(editor->toPlainText().toUtf8(), original);
                editor->redo();
                QCOMPARE(editor->toPlainText(), draft);
            }
        }
    }

    void cancelStandaloneSourceDraftBeforeCreatingExample()
    {
        QTemporaryDir workspace, parent;
        QVERIFY(workspace.isValid() && parent.isValid());
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspace.path()));
        QFile source(workspace.filePath("generated-project/src/user.cpp"));
        QVERIFY(source.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        QCOMPARE(source.write("// original\n"), 12);
        source.close();

        MainWindow window;
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        QVERIFY(!window.isV2Mode());
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
        QVERIFY(browser && browser->setWorkspacePath(workspace.path()));
        browser->openFile("src/user.cpp");
        auto *editor = window.findChild<QPlainTextEdit *>("workspacePreview");
        QVERIFY(editor && !editor->isReadOnly());
        editor->insertPlainText("// draft\n");
        const auto draft = editor->toPlainText();
        QVERIFY(browser->hasUnsavedChanges());
        int prompts = 0;
        QTimer answer;
        connect(&answer, &QTimer::timeout, &window, [&] {
            auto *box = browser->findChild<QMessageBox *>();
            if (!box || !box->isVisible()) return;
            ++prompts;
            // The chosen parent can become unsuitable during confirmation.
            if (prompts == 2)
                QFile::copy(EditorFixture::path("blueprint.json"), parent.filePath("blueprint.json"));
            if (prompts == 2 || prompts == 3) {
                for (auto *button : box->buttons())
                    if (box->buttonRole(button) == QMessageBox::DestructiveRole) {
                        button->click();
                        return;
                    }
            }
            box->reject();
        });
        answer.start(5);
        window.openOfflineExample(workspace.path());
        QCOMPARE(prompts, 0);
        window.openOfflineExample(parent.path());
        QCOMPARE(prompts, 1);
        QVERIFY(QDir(parent.path()).isEmpty());
        QVERIFY(browser->hasUnsavedChanges());
        window.openOfflineExample(parent.path());
        QCOMPARE(prompts, 2);
        QVERIFY(QFileInfo::exists(parent.filePath("blueprint.json")));
        QVERIFY(!window.isV2Mode());
        QVERIFY(browser->hasUnsavedChanges());
        QCOMPARE(editor->toPlainText(), draft);

        // A discard approved before the reader starts cannot cover later edits.
        QTemporaryDir retry;
        QVERIFY(retry.isValid());
        QSignalSpy loaded(&window, &MainWindow::v2LoadFinished);
        window.openOfflineExample(retry.path());
        QCOMPARE(prompts, 3);
        QVERIFY(browser->hasUnsavedChanges());
        editor->insertPlainText("// newer edit\n");
        const auto latest = editor->toPlainText();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
        QVERIFY(!loaded.first().first().toBool());
        QCOMPARE(prompts, 4);
        QVERIFY(!window.isV2Mode() && browser->hasUnsavedChanges());
        QCOMPARE(editor->toPlainText(), latest);
        QCOMPARE(EditorFixture::read(source.fileName()), QByteArray("// original\n"));
    }

    void offlineExampleWhilePreviousProjectCompiles()
    {
        QTemporaryDir project, parent;
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        window.recompileV2Project();
        QSignalSpy loaded(&window, &MainWindow::v2LoadFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
        QVERIFY(loaded.first().first().toBool());
        const auto root = QFileInfo(window.projectDirectory()).absoluteDir();
        QCOMPARE(QFileInfo(root.path()).absolutePath(), parent.path());
        auto *review = window.findChild<QAction *>("reviewExampleComputeAction");
        QVERIFY(review);
        QTRY_VERIFY_WITH_TIMEOUT(review->isVisible() && review->isEnabled(), 30000);
        for (const auto &id : {QStringLiteral("compute"), QStringLiteral("result")})
            QVERIFY(ReviewStore::loadLatest(root.filePath("workspace"), id).has_value());
        QVERIFY(!window.isV2GenerationAvailable());
    }

    void ordinaryToOfflineAndBack()
    {
        QTemporaryDir project, parent;
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        auto *settings = window.findChild<QAction *>("aiSettingsAction");
        QVERIFY(settings && settings->isEnabled());
        QVERIFY(window.findChild<QAction *>("openOfflineExampleAction")->isEnabled());
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        QVERIFY(!settings->isEnabled());
        QVERIFY(!window.isV2GenerationAvailable());
        QVERIFY(!window.findChild<QLineEdit *>("workspacePathEdit")->text().isEmpty());
        QVERIFY(EditorFixture::open(window, project.path()));
        QVERIFY(settings->isEnabled());
        QVERIFY(window.findChild<QLineEdit *>("workspacePathEdit")->text().isEmpty());
    }

    void newProjectChoosesParentAndCreatesOnlyBlueprint()
    {
        QTemporaryDir parent;
        MainWindow window;
        window.show();
        QSignalSpy checked(&window, &MainWindow::v2CompileFinished);
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        QSignalSpy created(&window, &MainWindow::v2CreateFinished);
        const QString name = QStringLiteral("中文 Project");
        const QDir root(parent.filePath(name));
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<BlueprintV2ProjectDialog *>();
            QVERIFY(dialog);
            auto dismiss = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            dialog->findChild<QLineEdit *>("v2ProjectNameEdit")->setText(name);
            dialog->findChild<QLineEdit *>("v2ProjectDirectoryEdit")->setText(parent.path());
            QVERIFY(!dialog->findChild<QLineEdit *>("v2ProjectIdEdit")->isVisible());
            QVERIFY(dialog->findChild<QLabel *>("v2ProjectLocation")->text().contains(name));
            auto *create = dialog->findChild<QPushButton *>("v2ProjectDialogAcceptButton");
            QTRY_VERIFY_WITH_TIMEOUT(create->isEnabled(), 25000);
            create->click();
        });
        window.findChild<QAction *>("newV2ProjectAction")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(created.size(), 1, 30000);
        QVERIFY(created.first().first().toBool());
        QCOMPARE(window.projectDirectory(), root.filePath("blueprint"));
        QVERIFY(QFileInfo(root.filePath("blueprint/blueprint.json")).isFile());
        QVERIFY(!root.exists("workspace") && !root.exists("build") && !root.exists("export"));
        QCOMPARE(window.findChild<QLineEdit *>("workspacePathEdit")->text(), root.filePath("workspace"));
        QCOMPARE(window.findChild<QLineEdit *>("buildDirectoryEdit")->text(), root.filePath("build"));
        QVERIFY(window.findChild<QLineEdit *>("exportTargetEdit")->text().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, 30000);
        QVERIFY(!checked.first().first().toBool());
        auto *toggle = window.findChild<QAction *>("buildExportDockAction");
        QVERIFY(toggle && toggle->isEnabled());
        toggle->trigger();
        for (auto buttonName : {"openProjectFolderButton", "copyProjectPathButton"}) {
            auto *button = window.findChild<QPushButton *>(buttonName);
            QVERIFY(button && button->isVisible() && button->isEnabled());
        }
        const auto repair = MainWindow::tr("Keep one Start and one End node, connect the steps and press F5.");
        QCOMPARE(window.findChild<QLabel *>("generationStatus")->toolTip(), repair);
        for (auto name : {"toolbarBuildAction", "toolbarExportAction", "runGeneratedAction",
                          "generateSelectedNodeAction", "generationPlanAction", "resumeReviewAction",
                          "prepareOutputAction"}) {
            auto *action = window.findChild<QAction *>(name);
            QVERIFY(action && !action->isEnabled());
            QCOMPARE(action->toolTip(), repair);
        }
        QVERIFY(!window.findChild<QPushButton *>("buildProjectButton")->isEnabled());
        QVERIFY(!window.findChild<QPushButton *>("exportProjectButton")->isEnabled());
        QVERIFY(window.findChild<QLabel *>("buildProjectSummary")->text().contains(name));
        QCOMPARE(window.findChild<QLabel *>("workspaceBrowserStatus")->text(),
                 WorkspaceBrowserWidget::tr("The workspace will be created automatically the first time you generate project files."));
        QVERIFY(!root.exists("workspace"));
    }

    void workspaceSnapshotChanges()
    {
        QTemporaryDir workspace;
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan && workspace.isValid());
        const auto original = plan->document;
        QVERIFY(ProjectScaffolder::createRuntime(original, workspace.path()));
        const auto manifest = workspace.filePath("generation-manifest.json");
        const auto bytes = EditorFixture::read(manifest);
        QVERIFY(!bytes.isEmpty());
        auto changed = [&](BlueprintDocument document, const QString &detail, bool same = true) {
            const auto inspection = WorkflowGuidance::inspectWorkspace(workspace.path(), document, {}, true);
            QCOMPARE(inspection.kind, WorkflowGuidance::WorkspaceKind::WrongWorkspace);
            QCOMPARE(inspection.earlierBlueprint, same);
            QVERIFY2(inspection.userDetail.contains(detail), qPrintable(inspection.userDetail));
            QVERIFY(!WorkflowGuidance::workspaceMatchesBlueprintSnapshot(workspace.path(), document));
            QVERIFY(!ProjectScaffolder::createRuntime(document, workspace.path()));
            QCOMPARE(EditorFixture::read(manifest), bytes);
        };
        auto version = original;
        version.nodes[1].name += " v2";
        changed(version, "node name");
        version = original;
        version.nodes[1].description += " step 2";
        changed(version, "description");
        version = original;
        auto extra = version.nodes[1];
        extra.id = "extra";
        version.nodes.append(extra);
        changed(version, "added node");
        version = original;
        version.nodes.removeAt(1);
        changed(version, "removed nodes");
        version = original;
        version.edges.first().target = version.nodes.last().id;
        changed(version, "connections");
        version = original;
        version.projectId += "_other";
        changed(version, original.projectId, false);
        QVERIFY(ProjectScaffolder::createRuntime(original, workspace.path()));
        QFile snapshot(workspace.filePath("generated-project/src/contracts/source-blueprint.json"));
        QVERIFY(snapshot.open(QIODevice::Append));
        QCOMPARE(snapshot.write(" "), 1);
        snapshot.close();
        changed(original, "damaged", false);
    }

    void acceptedSourceSurvivesReopenAndLayoutChanges()
    {
        QTemporaryDir project, workspace, copy, build;
        int requests = 0;
        auto client = [&](const AiProviderSettings &, QObject *parent) {
            ++requests;
            return new WorkspaceClient(parent);
        };
        const auto source = workspace.filePath("generated-project/src/modules/compute/implementation/worker.cpp");
        const auto manifest = workspace.filePath("generation-manifest.json");
        {
            MainWindow first(client);
            first.show();
            QVERIFY(EditorFixture::install(first, project.path()));
            first.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
            QVERIFY(EditorFixture::selectNode(first, 1));
            auto *generate = first.findChild<QAction *>("generateSelectedNodeAction");
            generate->trigger();
            auto *review = first.findChild<CandidateReviewDialog *>();
            QVERIFY(review);
            review->findChild<QPushButton *>("acceptCandidateButton")->click();
            review->close();
            QTRY_VERIFY(!first.findChild<CandidateReviewDialog *>());
            QCOMPARE(EditorFixture::read(source), QByteArray("// candidate"));
            QVERIFY(generate->isEnabled());
            generate->trigger();
            QCOMPARE(requests, 1);
        }
        const auto record = EditorFixture::read(manifest);
        MainWindow window(client);
        QVERIFY(window.setLanguage("en"));
        window.show();
        QVERIFY(EditorFixture::open(window, project.path()));
        auto *path = window.findChild<QLineEdit *>("workspacePathEdit");
        QCOMPARE(path->text(), workspace.path());
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        auto repeat = [&] {
            QVERIFY(EditorFixture::selectNode(window, 1));
            QVERIFY(generate->isEnabled());
            generate->trigger();
            QCOMPARE(requests, 1);
            QCOMPARE(EditorFixture::read(manifest), record);
        };
        repeat();
        auto *view = window.v2View()->graphicsView();
        auto *item = view->scene()->selectedItems().first();
        const auto from = view->mapFromScene(item->sceneBoundingRect().center());
        const auto before = window.v2View()->nodePosition(1);
        QTest::mousePress(view->viewport(), Qt::LeftButton, {}, from);
        QTest::mouseMove(view->viewport(), from + QPoint(65, 38));
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, from + QPoint(65, 38));
        QVERIFY(window.v2View()->nodePosition(1) != before);
        repeat();
        window.findChild<QLineEdit *>("buildDirectoryEdit")->setText(build.path());
        repeat();
        window.setBuildToolConfiguration(build.filePath("cmake"), {});
        repeat();
        QFile file(source);
        QVERIFY(file.open(QIODevice::Append));
        QCOMPARE(file.write(" user"), 5);
        file.close();
        repeat();
        QCOMPARE(EditorFixture::read(source), QByteArray("// candidate user"));
        QVERIFY(window.findChild<QLabel *>("generationStatus")->text().contains("Keep your edits"));
        MainWindow other(client);
        QVERIFY(other.setLanguage("en"));
        QVERIFY(EditorFixture::install(other, copy.path()));
        auto *otherPath = other.findChild<QLineEdit *>("workspacePathEdit");
        QVERIFY(otherPath->text().isEmpty());
        otherPath->setText(workspace.path());
        QVERIFY(EditorFixture::selectNode(other, 1));
        other.findChild<QAction *>("generateSelectedNodeAction")->trigger();
        QVERIFY(other.findChild<QLabel *>("generationStatus")->text().contains("different project directory"));
        QCOMPARE(requests, 1);
        QCOMPARE(EditorFixture::read(source), QByteArray("// candidate user"));
        QCOMPARE(EditorFixture::read(manifest), record);
        QTemporaryDir destination;
        QVERIFY(destination.isValid());
        const auto renamed = destination.filePath("renamed");
        QVERIFY(QDir().rename(workspace.path(), renamed));
        otherPath->setText(renamed);
        other.findChild<QAction *>("generateSelectedNodeAction")->trigger();
        QVERIFY(other.findChild<QLabel *>("generationStatus")->text().contains("different project directory"));
        QCOMPARE(requests, 1);
        QVERIFY(QDir().rename(renamed, workspace.path()));
    }

    void ordinaryProjectsSwitchAndRestoreOnlyKnownDirectoryIdentities()
    {
        QTemporaryDir parent, legacy, copy;
        ProjectPaths layout;
        QString error;
        QVERIFY(layout.create(parent.path(), "Alpha 1", &error));
        const auto project = layout.blueprint();
        QDir root(parent.filePath("Alpha 1"));
        QVERIFY(QFile::copy(EditorFixture::path("blueprint.json"), QDir(project).filePath("blueprint.json")));
        layout.commit();
        QVERIFY(!ProjectPaths::check(root.path(), "nested").isEmpty());
        const auto workspace = root.filePath("workspace");
        {
            MainWindow window;
            QVERIFY(EditorFixture::open(window, root.path()));
            QCOMPARE(window.projectDirectory(), project);
            QCOMPARE(window.findChild<QLineEdit *>("workspacePathEdit")->text(), workspace);
            QVERIFY(ProjectPaths::ensureWorkspace(project, workspace, &error));
            QVERIFY(root.exists("workspace"));
            const auto fields = {"workspacePathEdit", "buildDirectoryEdit", "exportTargetEdit", "deployTargetEdit"};
            const auto reloadWithCustomPaths = [&](const QString &directory) {
                for (auto field : fields) window.findChild<QLineEdit *>(field)->setText(parent.filePath(field));
                QVERIFY(EditorFixture::open(window, directory));
                for (auto field : fields) QCOMPARE(window.findChild<QLineEdit *>(field)->text(), parent.filePath(field));
                QCOMPARE(window.findChild<WorkspaceBrowserWidget *>()->workspacePath(), parent.filePath("workspacePathEdit"));
            };
            // An external editor can replace the file while keeping the directory.
            QVERIFY(root.rename("blueprint/blueprint.json", "original.json"));
            QVERIFY(QFile::copy(root.filePath("original.json"), root.filePath("blueprint/blueprint.json")));
            reloadWithCustomPaths(project);
            QVERIFY(EditorFixture::install(window, legacy.path()));
            for (auto field : fields) QVERIFY(window.findChild<QLineEdit *>(field)->text().isEmpty());
            reloadWithCustomPaths(legacy.path());
            QVERIFY(EditorFixture::open(window, project));
            QCOMPARE(window.findChild<QLineEdit *>("workspacePathEdit")->text(), workspace);
            QSignalSpy saved(&window, &MainWindow::v2SaveAsFinished);
            QVERIFY(window.saveProjectAs(copy.path()));
            QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
            QVERIFY(saved.first().first().toBool());
            for (auto field : fields) QVERIFY(window.findChild<QLineEdit *>(field)->text().isEmpty());
        }
        MainWindow reopened;
        QVERIFY(EditorFixture::open(reopened, root.path()));
        QCOMPARE(reopened.findChild<QLineEdit *>("workspacePathEdit")->text(), workspace);
        QVERIFY(root.rename("blueprint", "previous"));
        QVERIFY(root.mkdir("blueprint"));
        QVERIFY(ProjectPaths::managedRoot(project).isEmpty());
        QVERIFY(QFile::copy(root.filePath("previous/blueprint.json"), root.filePath("blueprint/blueprint.json")));
        QVERIFY(EditorFixture::open(reopened, root.path()));
        QVERIFY(reopened.findChild<QLineEdit *>("workspacePathEdit")->text().isEmpty());
        QVERIFY(reopened.findChild<QLineEdit *>("buildDirectoryEdit")->text().isEmpty());
    }

    void buildAndSaveAsKeepBlueprintDirectoriesSeparate()
    {
        QTemporaryDir parent;
        ProjectPaths layout;
        QString error;
        QVERIFY(layout.create(parent.path(), "Alpha", &error));
        QDir root(parent.filePath("Alpha"));
        QVERIFY(QFile::copy(EditorFixture::path("blueprint.json"), root.filePath("blueprint/blueprint.json")));
        layout.commit();
        QVERIFY(root.mkdir("build"));
        MainWindow window;
        QVERIFY(EditorFixture::open(window, root.path()));
        auto *build = window.findChild<QLineEdit *>("buildDirectoryEdit");
        auto *action = window.findChild<QAction *>("toolbarBuildAction");
        QVERIFY(build && action && action->isEnabled());
        QCOMPARE(build->text(), root.filePath("build"));
        QVERIFY(!window.saveProjectAs(build->text()));
        QVERIFY(QDir(build->text()).isEmpty());

        // A second project may still appear after the directory was selected.
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
        QVERIFY(ProjectPaths::ensureWorkspace(layout.blueprint(), root.filePath("workspace"), &error));
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, root.filePath("workspace")));
        QVERIFY(QFile::copy(EditorFixture::path("blueprint.json"), root.filePath("build/blueprint.json")));
        window.setBuildToolConfiguration(parent.filePath("unused-cmake"), {});
        action->trigger();
        QCOMPARE(window.statusBar()->currentMessage(),
                 MainWindow::tr("The build directory contains a blueprint project. Choose a different build directory."));
        QCOMPARE(QDir(build->text()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{"blueprint.json"});
        QVERIFY(ProjectPaths::conflictsWithBlueprint(root.filePath("build/objects")));
        QVERIFY(EditorFixture::open(window, root.path()));
        QVERIFY(build->text().isEmpty());

        QVERIFY(root.rename("build/blueprint.json", "other.json"));
        QVERIFY(root.mkdir("build/CMakeFiles"));
        QVERIFY(!ProjectPaths::conflictsWithBlueprint(root.filePath("build")));
        // CMake writes its own files here, even for an otherwise empty build.
        QVERIFY(QFile::copy(EditorFixture::path("blueprint.json"), root.filePath("build/CMakeFiles/blueprint.json")));
        QVERIFY(ProjectPaths::conflictsWithBlueprint(root.filePath("build")));
        QVERIFY(root.remove("build/CMakeFiles/blueprint.json"));
        QVERIFY(root.mkpath("build/blueprint"));
        QVERIFY(QFile::copy(EditorFixture::path("blueprint.json"), root.filePath("build/blueprint/blueprint.json")));
        QVERIFY(ProjectPaths::conflictsWithBlueprint(root.filePath("build")));
        QVERIFY(!ProjectPaths::conflictsWithBlueprint(root.filePath("build/another-build")));
    }

    void unconfirmedStartupPathDoesNotBlockOutputs()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto original = QDir::currentPath();
        const auto restore = qScopeGuard([&] { QDir::setCurrent(original); });
        QVERIFY(QDir::setCurrent(parent.path()));
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.findChild<QLineEdit *>("workspacePathEdit")->text().isEmpty());
        QVERIFY(QDir().mkdir("outputs"));
        QVERIFY(window.createOutputFolders(parent.filePath("outputs")));
    }

    void saveAsUsesExactSelectedDirectory()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto sibling = parent.filePath("copy");
        const auto selected = sibling + QChar(0x3000);
        QVERIFY(QDir().mkdir(sibling));
        QVERIFY(QDir().mkdir(selected));
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        const auto source = window.v2AcceptedSourceText().toUtf8();
        QSignalSpy saved(&window, &MainWindow::v2SaveAsFinished);
        QVERIFY(window.saveProjectAs(selected));
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
        QVERIFY(saved.first().first().toBool());
        QVERIFY(QDir(sibling).isEmpty());
        QCOMPARE(window.projectDirectory(), selected);
        QCOMPARE(EditorFixture::read(QDir(selected).filePath("blueprint.json")), source);
    }

    void pathAliasesDoNotRedirectOutput()
    {
        QTemporaryDir target, project;
        QVERIFY(target.isValid() && project.isValid());
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        QStringList suffixes{QString(QChar::Null) + QStringLiteral("ignored")};
#ifdef Q_OS_WIN
        suffixes << QStringLiteral(" ") << QStringLiteral(".");
#endif
        for (const auto &suffix : suffixes) {
            const auto alias = target.path() + suffix;
            QVERIFY(!window.saveProjectAs(alias));
            QVERIFY(!window.createOutputFolders(alias));
            QVERIFY(!EditorExample::create(alias));
            QCOMPARE(window.projectDirectory(), project.path());
            QVERIFY(QDir(target.path()).isEmpty());
        }
    }

    void exportUsesExactSelectedDirectories_data()
    {
        QTest::addColumn<bool>("workspaceSuffix");
        QTest::newRow("workspace") << true;
        QTest::newRow("destination") << false;
    }

    void exportUsesExactSelectedDirectories()
    {
        QFETCH(bool, workspaceSuffix);
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto workspace = parent.filePath("workspace");
        const auto destination = parent.filePath("destination");
        const auto sibling = workspaceSuffix ? workspace : destination;
        const auto selected = sibling + QChar(0x3000);
        QVERIFY(QDir().mkdir(workspace));
        QVERIFY(QDir().mkdir(destination));
        QVERIFY(QDir().mkdir(selected));
        const auto from = workspaceSuffix ? selected : workspace;
        const auto to = workspaceSuffix ? destination : selected;
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, from));
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(from);
        window.findChild<QLineEdit *>("exportTargetEdit")->setText(to);
        QSignalSpy exported(&window, &MainWindow::exportFinished);
        window.findChild<QAction *>("toolbarExportAction")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 1, 30000);
        QVERIFY(exported.first().first().toBool());
        QVERIFY(QDir(sibling).isEmpty());
        QVERIFY(QFileInfo::exists(QDir(to).filePath("CMakeLists.txt")));
        QCOMPARE(EditorFixture::read(QDir(to).filePath("generation-manifest.json")),
                 EditorFixture::read(QDir(from).filePath("generation-manifest.json")));
    }

    void outputDirectoryControlsHaveLocalizedNames()
    {
        MainWindow window;
        for (auto language : {"zh_CN", "en"}) {
            QVERIFY(window.setLanguage(language));
            const auto check = [&](const char *fieldName, const char *buttonName, const char *title) {
                auto *field = window.findChild<QLineEdit *>(fieldName);
                auto *button = window.findChild<QPushButton *>(buttonName);
                QVERIFY(field && button);
                const auto name = MainWindow::tr(title);
                QCOMPARE(field->accessibleName(), name);
                QVERIFY(button->accessibleName().contains(name));
                QVERIFY(button->accessibleName().contains(button->text()));
            };
            check("workspacePathEdit", "browseWorkspaceButton", "Workspace root");
            check("buildDirectoryEdit", "buildDirectoryEditBrowse", "Build directory");
            check("exportTargetEdit", "exportTargetEditBrowse", "Empty export directory");
        }
    }

    void advancedOutputFitsShortOfflineWindow()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        MainWindow window;
        window.resize(1024, 640);
        window.show();
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());

        auto *dock = window.findChild<QDockWidget *>("buildExportDock");
        auto *options = window.findChild<QPushButton *>("advancedBuildButton");
        auto *area = window.findChild<QScrollArea *>("buildFormScrollArea");
        auto *log = window.findChild<QPlainTextEdit *>("buildLog");
        auto *add = window.findChild<QPushButton *>("v2AddNodeButton");
        auto *prepare = window.findChild<QAction *>("prepareOutputAction");
        QVERIFY(dock && options && area && log && add && prepare);
        QVERIFY(!prepare->isEnabled());
        dock->show();
        for (const auto *language : {"zh_CN", "en"}) {
            QVERIFY(window.setLanguage(language));
            QCOMPARE(prepare->toolTip(), MainWindow::tr("The offline example uses its own output folders."));
            QVERIFY(!add->isEnabled());
            QCOMPARE(add->toolTip(), language == QStringLiteral("zh_CN")
                ? QStringLiteral("请先在节点库中选择一种节点。")
                : QStringLiteral("Select a node type in the library first."));
            QTRY_VERIFY(options->isVisible());
            QTest::mouseClick(options, Qt::LeftButton);
            QTRY_VERIFY(area->isVisible() && area->verticalScrollBar()->maximum() > 0);
            auto *viewport = area->viewport();
            for (const auto *name : {"workspacePathEdit", "buildDirectoryEdit", "exportTargetEdit"}) {
                auto *field = window.findChild<QLineEdit *>(name);
                QVERIFY(field);
                auto *row = field->parentWidget();
                QTRY_VERIFY(viewport->rect().contains(QRect(row->mapTo(viewport, QPoint()), row->size())));
            }
            QTRY_VERIFY(window.minimumSizeHint().height() <= 640);
            QVERIFY(window.width() <= 1024 && window.height() <= 640);
            QVERIFY(log->isVisible() && log->height() >= log->minimumHeight());
            QTest::mouseClick(options, Qt::LeftButton);
            QTRY_VERIFY(!area->isVisible());
        }
    }

    void smallWindowOutputFieldsAndErrorFocus()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        MainWindow window;
        QVERIFY(window.setLanguage("zh_CN"));
        window.resize(1040, 650);
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.createOutputFolders(parent.path()));
        auto *area = window.findChild<QScrollArea *>("buildFormScrollArea");
        auto *source = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *build = window.findChild<QLineEdit *>("buildDirectoryEdit");
        auto *target = window.findChild<QLineEdit *>("exportTargetEdit");
        auto *cmake = window.findChild<QLineEdit *>("cmakeExecutableEdit");
        auto *args = window.findChild<QLineEdit *>("cmakeConfigureArgumentsEdit");
        auto *options = window.findChild<QPushButton *>("advancedBuildButton");
        auto *exportButton = window.findChild<QPushButton *>("exportProjectButton");
        auto *buildButton = window.findChild<QPushButton *>("buildProjectButton");
        QVERIFY(area && source && build && target && cmake && args && options && exportButton && buildButton);
        const auto visible = [area](QWidget *field) {
            auto *viewport = area->viewport();
            return field->isVisible() && viewport->rect().contains(QRect(field->mapTo(viewport, QPoint()), field->size()));
        };
        const auto checkExpandedForm = [&] {
            QVERIFY(!area->isVisible());
            QTest::mouseClick(options, Qt::LeftButton);
            QTRY_VERIFY(visible(source) && visible(build) && visible(target));
            auto *scroll = area->verticalScrollBar();
            QTRY_VERIFY(scroll->maximum() > 0);
            scroll->setValue(scroll->maximum());
            QTRY_VERIFY(visible(cmake) && visible(args));
        };
        checkExpandedForm();
        target->setText(QStringLiteral("relative"));
        QTest::mouseClick(exportButton, Qt::LeftButton);
        QTRY_VERIFY(target->hasFocus() && visible(target));
        QCOMPARE(target->selectedText(), target->text());
        build->setText(QStringLiteral("relative"));
        QTest::mouseClick(buildButton, Qt::LeftButton);
        QTRY_VERIFY(build->hasFocus() && visible(build));
        QCOMPARE(build->selectedText(), build->text());
        QTest::mouseClick(options, Qt::LeftButton);
        QVERIFY(!area->isVisible());
        source->setText(QStringLiteral("relative"));
        QTest::mouseClick(exportButton, Qt::LeftButton);
        QTRY_VERIFY(source->hasFocus() && visible(source));
        QCOMPARE(source->selectedText(), source->text());
        QTest::mouseClick(options, Qt::LeftButton);
        QVERIFY(window.setLanguage("en"));
        window.setTheme(EditorTheme::Theme::Dark);
        checkExpandedForm();
    }

    void buildFailureHintsUseOnlyCurrentResult()
    {
        MainWindow window;
        QVERIFY(window.setLanguage("en"));
        auto *service = window.findChild<BuildService *>();
        auto *log = window.findChild<QPlainTextEdit *>("buildLog");
        auto *options = window.findChild<QPushButton *>("advancedBuildButton");
        QVERIFY(service && log && options);
        const auto fail = [&](const BuildResult &result) {
            const auto offset = log->toPlainText().size();
            if (!result.standardOutput.isEmpty()) emit service->standardOutput(BuildStage::Configure, result.standardOutput);
            if (!result.standardError.isEmpty()) emit service->standardError(BuildStage::Configure, result.standardError);
            emit service->finished(result);
            return log->toPlainText().mid(offset);
        };
        BuildResult missingQt;
        missingQt.standardError = "Could not find Qt6Config.cmake\n";
        missingQt.error = "configure failed";
        QVERIFY(fail(missingQt).contains("Qt 6 was not found"));
        QVERIFY(options->isChecked());

        BuildResult codeError;
        codeError.standardError = "main.cpp:3: error: expected expression\n";
        codeError.error = "build failed";
        const auto retry = fail(codeError);
        QVERIFY(retry.contains(codeError.standardError));
        QVERIFY(!retry.contains("Qt 6 was not found"));
        QVERIFY(log->toPlainText().contains(missingQt.standardError));

        BuildResult missingCompiler;
        missingCompiler.standardOutput = "CMAKE_CXX_COMPILER not set\n";
        missingCompiler.error = "configure failed";
        const auto compiler = fail(missingCompiler);
        QVERIFY(compiler.contains("Install a C++ compiler"));
        QVERIFY(!compiler.contains("Qt 6 was not found"));

        missingQt.cmakeFailedToStart = true;
        missingQt.error = "Could not start CMake";
        const auto launch = fail(missingQt);
        QVERIFY(launch.contains("Check the CMake executable"));
        QVERIFY(!launch.contains("Qt 6 was not found"));
    }

    void buildToolRecovery_data()
    {
        QTest::addColumn<QString>("diagnostic");
        QTest::addColumn<QString>("en");
        QTest::addColumn<QString>("zh");
        QTest::newRow("old-cmake") << "CMake 3.22 or higher is required. You are running version 3.18"
                                    << "CMake 3.22" << "升级到 CMake 3.22";
        QTest::newRow("generator") << "CMake Error: Could not create named generator Unknown"
                                   << "cmake --help" << "生成器";
        QTest::newRow("generator-change") << "Does not match the generator used previously: Ninja"
                                          << "empty build directory" << "空构建目录";
        QTest::newRow("source-change") << "does not match the source used to generate cache"
                                       << "empty build directory" << "空构建目录";
        QTest::newRow("ninja-first") << "CMAKE_MAKE_PROGRAM is not set.\nCMAKE_CXX_COMPILER not set"
                                     << "ninja --version" << "构建工具";
        QTest::newRow("compiler") << "No CMAKE_CXX_COMPILER could be found."
                                  << "g++ --version" << "编译器";
        QTest::newRow("qt6") << "Qt6Config.cmake\nqt6-config.cmake"
                             << "lib/cmake/Qt6" << "Qt 安装目录";
        QTest::newRow("qt-test") << "Could not find Qt6TestConfig.cmake"
                                 << "Qt Test" << "Qt Test";
    }

    void buildToolRecovery()
    {
        QFETCH(QString, diagnostic);
        QFETCH(QString, en);
        QFETCH(QString, zh);
        MainWindow window;
        auto *service = window.findChild<BuildService *>();
        auto *log = window.findChild<QPlainTextEdit *>("buildLog");
        auto *generator = window.findChild<QLineEdit *>("buildGeneratorEdit");
        auto *qt = window.findChild<QLineEdit *>("qtPrefixEdit");
        QVERIFY(service && log && generator && qt);
        generator->setText("custom-generator");
        qt->setText("custom-kit");
        for (const auto &language : {QStringLiteral("en"), QStringLiteral("zh_CN")}) {
            QVERIFY(window.setLanguage(language));
            BuildResult result;
            result.configureStarted = true;
            result.configureExitCode = 1;
            result.error = "configure failed";
            result.standardError = diagnostic;
            log->clear();
            emit service->finished(result);
            const auto hint = language == "en" ? en : zh;
            QVERIFY2(log->toPlainText().contains(hint), qPrintable(log->toPlainText()));
            if (diagnostic.contains("MAKE_PROGRAM"))
                QVERIFY(!log->toPlainText().contains("g++ --version"));
            QCOMPARE(generator->text(), QStringLiteral("custom-generator"));
            QCOMPARE(qt->text(), QStringLiteral("custom-kit"));

            // A compiler error in the second stage must not reuse configure warnings.
            result.buildStarted = true;
            result.configureExitCode = 0;
            result.buildExitCode = 1;
            result.error = "build failed";
            log->clear();
            emit service->finished(result);
            QVERIFY(!log->toPlainText().contains(hint));
        }
    }

    void outputSettingsRecoverFromInvalidBuildOptions_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("input");
        QTest::newRow("empty-executable") << "cmakeExecutableEdit" << "";
        QTest::newRow("missing-executable") << "cmakeExecutableEdit" << "missing";
        QTest::newRow("reserved-argument") << "cmakeConfigureArgumentsEdit" << "-B other";
        QTest::newRow("generator-is-option") << "buildGeneratorEdit" << "-Bother";
        QTest::newRow("empty-build") << "buildDirectoryEdit" << "";
    }

    void outputSettingsRecoverFromInvalidBuildOptions()
    {
        QFETCH(QString, name);
        QFETCH(QString, input);
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
        MainWindow window;
        QVERIFY(window.setLanguage("zh_CN"));
        window.resize(1040, 650);
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.createOutputFolders(parent.path()));
        auto *source = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *options = window.findChild<QPushButton *>("advancedBuildButton");
        auto *build = window.findChild<QPushButton *>("buildProjectButton");
        auto *field = window.findChild<QLineEdit *>(name);
        auto *area = window.findChild<QScrollArea *>("buildFormScrollArea");
        QVERIFY(source && build && field && area && options);
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, source->text()));
        const auto value = input == "missing" ? parent.filePath("no-such-cmake") : input;
        options->setChecked(true);
        field->setText(value);
        options->setChecked(false);
        QTest::mouseClick(build, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasFocus(), 3000);
        auto *viewport = area->viewport();
        QTRY_VERIFY(viewport->rect().contains(QRect(field->mapTo(viewport, QPoint()), field->size())));
        QCOMPARE(field->selectedText(), value);
        QVERIFY(options->isChecked());
        QVERIFY(window.statusBar()->currentMessage().contains(name == "buildDirectoryEdit"
            ? QStringLiteral("构建") : QStringLiteral("CMake")));
        QVERIFY(window.v2View()->operationStatus().isEmpty());
    }

    void keepBuildFilesOutsideTheExportFolder()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
        MainWindow window;
        QVERIFY(window.setLanguage("zh_CN"));
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.createOutputFolders(parent.path()));
        auto *source = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *build = window.findChild<QLineEdit *>("buildDirectoryEdit");
        auto *target = window.findChild<QLineEdit *>("exportTargetEdit");
        auto *runExport = window.findChild<QAction *>("toolbarExportAction");
        auto *runBuild = window.findChild<QAction *>("toolbarBuildAction");
        QVERIFY(source && build && target && runExport && runBuild);
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, source->text()));
        const auto destination = target->text();
        target->setText(build->text());
        QSignalSpy exported(&window, &MainWindow::exportFinished);
        runExport->trigger();
        QVERIFY(exported.isEmpty());
        QVERIFY(QDir(build->text()).isEmpty());
        QTRY_VERIFY(target->hasFocus());
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("构建目录")));
        target->setText(destination);
        runExport->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 1, 30000);
        QVERIFY(exported.first().first().toBool());
        QVERIFY(QFileInfo::exists(QDir(destination).filePath("CMakeLists.txt")));
        window.findChild<QLineEdit *>("cmakeExecutableEdit")->clear();
        build->setText(QDir(destination).filePath("objects"));
        runBuild->trigger();
        QTRY_VERIFY(build->hasFocus());
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("导出目录")));
        QVERIFY(!QFileInfo::exists(build->text()));
        // With no target the picker must open before the export. Cancel leaves
        // the previous export and all paths untouched.
        target->clear();
        QTemporaryDir next;
        QVERIFY(next.isValid());
        const auto workspace = source->text();
        const auto objects = build->text();
        int pickers = 0;
        QTimer dialogs;
        connect(&dialogs, &QTimer::timeout, &window, [&] {
            auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!picker) return;
            ++pickers;
            if (pickers == 2) {
                picker->setDirectory(next.path());
                picker->selectFile(next.path());
                QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
            } else {
                picker->reject();
            }
        });
        dialogs.start(5);
        runExport->trigger();
        QCOMPARE(pickers, 1);
        QCOMPARE(exported.size(), 1);
        QVERIFY(target->text().isEmpty());
        QCOMPARE(source->text(), workspace);
        QCOMPARE(build->text(), objects);
        QVERIFY(QFileInfo::exists(QDir(destination).filePath("CMakeLists.txt")));
        QVERIFY(QDir(next.path()).isEmpty());
        runExport->trigger();
        dialogs.stop();
        QCOMPARE(pickers, 2);
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 2, 30000);
        QVERIFY(exported.last().first().toBool());
        QCOMPARE(target->text(), next.path());
        QVERIFY(QFileInfo::exists(next.filePath("CMakeLists.txt")));
        QVERIFY(!QFileInfo::exists(objects));
    }

    void openExportFolderUsesOnlyTheCompletedDestination()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
        MainWindow window;
        QVERIFY(window.setLanguage("zh_CN"));
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.createOutputFolders(parent.path()));
        auto *source = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *target = window.findChild<QLineEdit *>("exportTargetEdit");
        auto *action = window.findChild<QAction *>("toolbarExportAction");
        auto *open = window.findChild<QPushButton *>("openExportFolderButton");
        QVERIFY(source && target && action && open);
        QVERIFY(open->isHidden());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, source->text()));
        m_openedDirectories.clear();
        QDesktopServices::setUrlHandler("file", this, "captureDirectory");
        const auto reset = qScopeGuard([] { QDesktopServices::unsetUrlHandler("file"); });
        const auto destination = target->text();
        QSignalSpy exported(&window, &MainWindow::exportFinished);
        action->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 1, 30000);
        QVERIFY(exported.first().first().toBool());
        QTRY_VERIFY(open->isVisible());
        QCOMPARE(open->text(), QStringLiteral("打开导出目录"));
        QVERIFY(QFileInfo::exists(QDir(destination).filePath("CMakeLists.txt")));
        QTest::mouseClick(open, Qt::LeftButton);
        QCOMPARE(m_openedDirectories, QList<QUrl>{QUrl::fromLocalFile(destination)});

        // A replacement directory at the same path is not the completed export.
        QVERIFY(QDir().rename(destination, destination + "-old"));
        QVERIFY(QDir().mkdir(destination));
        open->click();
        QCOMPARE(m_openedDirectories.size(), 1);
        QVERIFY(open->isHidden());
        action->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 2, 30000);
        QVERIFY(exported.last().first().toBool());
        QTRY_VERIFY(open->isVisible());
        target->setText(parent.path());
        QVERIFY(open->isHidden());
        action->trigger();
        QVERIFY(open->isHidden());
        QTRY_VERIFY(target->hasFocus());
        QCOMPARE(target->selectedText(), target->text());
        QCOMPARE(m_openedDirectories.size(), 1);
    }

    void chineseExportExplainsOccupiedFolderAndRecovers()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
        MainWindow window;
        QVERIFY(window.setLanguage("zh_CN"));
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.createOutputFolders(parent.path()));
        auto *source = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *target = window.findChild<QLineEdit *>("exportTargetEdit");
        auto *log = window.findChild<QPlainTextEdit *>("buildLog");
        auto *action = window.findChild<QAction *>("toolbarExportAction");
        auto *button = window.findChild<QPushButton *>("exportProjectButton");
        QVERIFY(source && target && log && action && button);
        const QDir workspace(source->text()), occupied(target->text());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspace.path()));
        QFile keep(occupied.filePath("keep.txt"));
        QVERIFY(keep.open(QIODevice::WriteOnly));
        QCOMPARE(keep.write("keep"), 4);
        keep.close();
        QVERIFY(!window.v2View()->operationStatus().isEmpty());

        QSignalSpy exported(&window, &MainWindow::exportFinished);
        action->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 1, 30000);
        QVERIFY(!exported.first().first().toBool());
        QCOMPARE(occupied.entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{"keep.txt"});
        QCOMPARE(EditorFixture::read(keep.fileName()), QByteArray("keep"));
        QCOMPARE(target->text(), occupied.path());
        const auto failure = log->toPlainText().trimmed().section('\n', -1);
        QVERIFY2(failure.contains(QStringLiteral("导出失败")) && failure.contains(QStringLiteral("另选"))
                 && failure.contains(QStringLiteral("已存在的空文件夹"))
                 && failure.contains(QStringLiteral("原有文件未改动")), qPrintable(failure));
        QCOMPARE(window.statusBar()->currentMessage(), failure);
        QVERIFY(window.v2View()->operationStatus().isEmpty());
        QCoreApplication::processEvents();
        const auto viewport = window.v2View()->graphicsView()->viewport()->size();

        const auto retry = parent.filePath("retry");
        QVERIFY(QDir().mkdir(retry));
        target->setText(retry);
        button->click();
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 2, 30000);
        QVERIFY(exported.last().first().toBool());
        QVERIFY(QFileInfo::exists(QDir(retry).filePath("CMakeLists.txt")));
        QCOMPARE(EditorFixture::read(QDir(retry).filePath("generation-manifest.json")),
                 EditorFixture::read(workspace.filePath("generation-manifest.json")));
        QCOMPARE(EditorFixture::read(keep.fileName()), QByteArray("keep"));
        const auto success = window.statusBar()->currentMessage();
        QVERIFY2(success.contains(QStringLiteral("导出成功")) && !success.contains(QStringLiteral("失败")),
                 qPrintable(success));
        QVERIFY(log->toPlainText().contains(failure));
        QVERIFY(log->toPlainText().trimmed().endsWith(success));
        QVERIFY(window.v2View()->operationStatus().isEmpty());
        QCoreApplication::processEvents();
        QCOMPARE(window.v2View()->graphicsView()->viewport()->size(), viewport);
    }

    void outputParentProtectsExactConfiguredDirectory()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        const auto sibling = parent.filePath("release");
        const auto selected = sibling + QChar(0x3000);
        QVERIFY(QDir().mkdir(sibling));
        QVERIFY(QDir().mkdir(selected));
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        window.findChild<QLineEdit *>("exportTargetEdit")->setText(selected);
        QVERIFY(!window.createOutputFolders(selected));
        QVERIFY(QDir(selected).isEmpty());
        QVERIFY(window.createOutputFolders(sibling));
    }

    void outputParentRespectsCustomPaths()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        const QDir root(parent.path());
        const QStringList fields{"workspacePathEdit", "buildDirectoryEdit", "exportTargetEdit"};
        const QStringList names{"my data", "compiled", "release"};
        for (int i = 0; i < fields.size(); ++i) {
            QVERIFY(root.mkpath(names[i] + "/intermediate/objects"));
            const auto path = QDir::toNativeSeparators(root.filePath(names[i] + "/intermediate/../"));
            window.findChild<QLineEdit *>(fields[i])->setText(path);
        }
        for (const auto &name : names) {
            const QDir output(root.filePath(name));
            QVERIFY(!window.createOutputFolders(output.path()));
            QVERIFY(!window.createOutputFolders(output.filePath("intermediate/objects")));
            QVERIFY(QDir(output.filePath("intermediate/objects")).isEmpty());
            QCOMPARE(output.entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{"intermediate"});
        }
        for (int i = 0; i < fields.size(); ++i)
            QCOMPARE(window.findChild<QLineEdit *>(fields[i])->text(),
                     QDir::toNativeSeparators(root.filePath(names[i] + "/intermediate/../")));
        QVERIFY(root.mkdir("release-copy"));
        QVERIFY(window.createOutputFolders(root.filePath("release-copy")));
    }

    void outputParentRecognizesIncompleteAndRenamedOutputs()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        const QDir root(parent.path());
        QString error;
        QVERIFY(root.mkpath("QtBlueprint-output-aB12Cd/other/deep"));
        QVERIFY(!EditorExample::checkOutputParentDirectory(
            root.filePath("QtBlueprint-output-aB12Cd/other/deep"), &error));
        QVERIFY(!error.isEmpty());

        // Ordinary build folders and similarly named siblings are valid.
        QVERIFY(root.mkpath("archive/build/debug"));
        QVERIFY(root.mkdir("archive/workspace"));
        QVERIFY(EditorExample::checkOutputParentDirectory(root.filePath("archive/build/debug"), &error));
        QVERIFY(error.isEmpty());
        QVERIFY(root.mkdir("archive/export"));
        QVERIFY(!EditorExample::checkOutputParentDirectory(root.filePath("archive"), &error));
        QVERIFY(!EditorExample::checkOutputParentDirectory(root.filePath("archive/build/debug"), &error));
        QVERIFY(root.mkdir("archive-copy"));
        QVERIFY(EditorExample::checkOutputParentDirectory(root.filePath("archive-copy"), &error));
        QVERIFY(root.mkpath("standalone/CMakeFiles"));
        QFile cache(root.filePath("standalone/CMakeCache.txt"));
        QVERIFY(cache.open(QIODevice::WriteOnly));
        cache.close();
        QVERIFY(!EditorExample::checkOutputParentDirectory(root.filePath("standalone/CMakeFiles"), &error));
#ifdef Q_OS_WIN
        const auto alias = root.filePath("ARCHIVE-COPY");
#else
        const auto alias = root.filePath("linked");
        QVERIFY(QFile::link(root.filePath("archive-copy"), alias));
#endif
        QVERIFY(!EditorExample::checkOutputParentDirectory(root.filePath("archive-copy"), &error, {alias}));
        QVERIFY(EditorExample::checkOutputParentDirectory(root.path(), &error));
    }

    void projectRootAndDescendantsRejectExamplesAndOutputs()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        QDir root(parent.path());
        QVERIFY(root.mkpath("existing/blueprint"));
        QVERIFY(root.mkpath("existing/notes/subdir"));
        QVERIFY(QFile::copy(EditorFixture::path("blueprint.json"), root.filePath("existing/blueprint/blueprint.json")));
        for (const auto &relative : {"existing", "existing/notes/subdir"}) {
            const auto directory = root.filePath(relative);
            const auto before = QDir(directory).entryList();
            QString error;
            QVERIFY(!EditorExample::checkOutputParentDirectory(directory, &error));
            QVERIFY(!EditorExample::create(directory, &error));
            QCOMPARE(QDir(directory).entryList(), before);
        }
        QVERIFY(EditorExample::checkOutputParentDirectory(parent.path(), nullptr));
    }

    void offlineExampleDoesNotConsumePreparedOutputs()
    {
        QTemporaryDir parent, project;
        QVERIFY(parent.isValid() && project.isValid());
        MainWindow window;
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.createOutputFolders(parent.path()));
        const QDir root = QFileInfo(window.findChild<QLineEdit *>("exportTargetEdit")->text()).absoluteDir();
        QString error;
        // A separate welcome window knows nothing about this window's configured paths.
        for (const auto &name : {"export", "workspace", "build"}) {
            const QDir output(root.filePath(name));
            QVERIFY(!EditorExample::create(output.path(), &error));
            QVERIFY(!error.isEmpty());
            QVERIFY(output.isEmpty());
        }
        QVERIFY(!EditorExample::create(root.path(), &error));
        QVERIFY(root.mkpath("build/intermediate/objects"));
        const auto nested = root.filePath("build/intermediate/objects");
        QVERIFY(!EditorExample::create(nested, &error));
        QVERIFY(QDir(nested).isEmpty());
        const auto example = EditorExample::create(parent.path(), &error);
        QVERIFY2(example, qPrintable(error));
        QCOMPARE(QFileInfo(QFileInfo(example->project).absolutePath()).absolutePath(), parent.path());
        QVERIFY(QDir(root.filePath("export")).isEmpty());
    }

    void offlineExampleSupportsNodeProperties()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        int requests = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *owner) {
            return new CountingClient(requests, owner);
        });
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        checkOfflineGeneration(window, requests);
        auto *edit = window.findChild<QPushButton *>("v2EditValuesButton");
        QVERIFY(edit && edit->isEnabled());
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("v2EditValuesDialog");
            QVERIFY(dialog);
            QLineEdit *name = nullptr;
            for (auto *input : dialog->findChildren<QLineEdit *>())
                if (input->property("propertyName").toString() == "name") name = input;
            auto *description = dialog->findChild<QPlainTextEdit *>("v2DescriptionEdit");
            auto *apply = dialog->findChild<QPushButton *>("v2ApplyPreviewButton");
            if (!name || !description || !apply) {
                dialog->reject();
                QFAIL("Missing editable node properties");
            }
            name->setText("Edited computation");
            description->setPlainText("Calculate offline");
            apply->click();
        });
        edit->click();
        QVERIFY(window.canUndoV2());
        auto *panel = window.findChild<QPlainTextEdit *>("v2Properties");
        QVERIFY(panel && panel->toPlainText().contains("Edited computation"));
        QVERIFY(panel->toPlainText().contains("Calculate offline"));
        checkOfflineGeneration(window, requests);
    }

    void offlineExampleRequiresExplicitReview_data()
    {
        QTest::addColumn<bool>("resultFirst");
        QTest::newRow("compute-first") << false;
        QTest::newRow("result-first") << true;
    }

    void offlineExampleRequiresExplicitReview()
    {
        QFETCH(bool, resultFirst);
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        int providerCalls = 0;
        MainWindow w([&](const AiProviderSettings &, QObject *) -> IAiClient * {
            ++providerCalls;
            return nullptr;
        });
        w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        w.resize(1150, 740);
        w.show();
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
        w.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
        QVERIFY(loaded.first().first().toBool());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY2(compiled.first().first().toBool(), qPrintable(w.v2CompileError()));
        checkInitialCanvas(w);
        QVERIFY(!w.findChild<QDockWidget *>("buildExportDock")->isVisible());
        QVERIFY(w.v2View()->graphicsView()->transform().m11() > 0.65);
        QVERIFY(!w.findChild<QWidget *>("welcomePanel")->isVisible());
        QVERIFY(!w.findChild<QAction *>("prepareOutputAction")->isEnabled());
        const QDir root(QFileInfo(w.projectDirectory()).absolutePath());
        QCOMPARE(QFileInfo(root.path()).absolutePath(), parent.path());
        const auto bundle = EditorFixture::read(BlueprintV2ProjectDialog::builtInBundlePath());
        QCOMPARE(EditorFixture::read(root.filePath("trust.json")), bundle);
        auto expected = QJsonDocument::fromJson(EditorFixture::read(EditorFixture::path("blueprint.json"))).object();
        expected.insert("pluginLocks", QJsonDocument::fromJson(bundle).object().value("trustedLocks"));
        const auto source = EditorFixture::read(root.filePath("project/blueprint.json"));
        QCOMPARE(QJsonDocument::fromJson(source).object(), expected);
        QCOMPARE(WorkspaceIo::sha256(source), EditorExample::sourceDigest());
        QCOMPARE(w.findChild<QLineEdit *>("workspacePathEdit")->text(), root.filePath("workspace"));
        QCOMPARE(w.findChild<QLineEdit *>("buildDirectoryEdit")->text(), root.filePath("build"));
        QCOMPARE(w.findChild<QLineEdit *>("exportTargetEdit")->text(), root.filePath("export"));
        QString error;
        QVERIFY(!EditorExample::create(root.filePath("project"), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(EditorFixture::selectNode(w, 1));
        QVERIFY(!w.findChild<QAction *>("generateSelectedNodeAction")->isEnabled());
        auto *status = w.findChild<QLabel *>("v2OperationStatus");
        QVERIFY(status && !status->text().contains("/2"));
        const QStringList order = resultFirst ? QStringList{"Result", "Compute"} : QStringList{"Compute", "Result"};
        for (const auto &name : order) {
            const QString id = name.toLower();
            const auto file = root.filePath("workspace/generated-project/src/modules/%1/implementation/%1.cpp").arg(id);
            QVERIFY(!QFileInfo::exists(file));
            auto *button = w.findChild<QAbstractButton *>("reviewExample" + name);
            // After reopening, the toolbar lays out the restored actions on the next event loop turn.
            QTRY_VERIFY2_WITH_TIMEOUT(button && button->isVisible() && button->isEnabled(),
                                      qPrintable(status->text()), 3000);
            if (name == order.last() && resultFirst)
                w.findChild<QLineEdit *>("buildDirectoryEdit")->clear();
            button->click();
            auto *dialog = w.findChild<CandidateReviewDialog *>();
            QVERIFY(dialog);
            QVERIFY(dialog->findChild<QWidget *>("reviewCommentsPanel")->isHidden());
            auto *files = dialog->findChild<QListWidget *>("candidateFiles");
            auto *accept = dialog->findChild<QPushButton *>("acceptCandidateButton");
            QVERIFY(files && accept);
            QCOMPARE(files->count(), 1);
            files->setCurrentRow(0);
            QVERIFY(accept->isEnabled());
            QVERIFY(!QFileInfo::exists(file));
            accept->click();
            dialog->reject();
            QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
            QCOMPARE(EditorFixture::read(file), EditorFixture::read(EditorFixture::path("candidates/%1.cpp").arg(id)));
            const auto progress = status->text();
            if (name == order.first()) {
                const auto *next = w.findChild<QAction *>("reviewExample" + order.last() + "Action");
                QVERIFY(next && progress.contains("1/2") && progress.contains(next->text()));
                if (resultFirst) {
                    const auto pending = root.filePath("workspace/candidates/example_compute/compute/src/modules/compute/implementation/compute.cpp");
                    const auto moved = root.filePath("held-compute.cpp");
                    QVERIFY(QFile::rename(pending, moved));
                    QVERIFY(reopenExample(w, root.filePath("project")));
                    QVERIFY(!status->text().contains("1/2"));
                    QVERIFY(QFile::rename(moved, pending));
                } else {
                    w.findChild<QLineEdit *>("workspacePathEdit")->setText(parent.path());
                    QVERIFY(!next->isVisible());
                    QVERIFY(status->text().isEmpty());
                }
            } else {
                QCOMPARE(progress, MainWindow::tr("Offline example — 2/2 accepted. Check Output settings, then build."));
            }
            QVERIFY(reopenExample(w, root.filePath("project")));
            QCOMPARE(status->text(), progress);
        }
        if (resultFirst) {
            // Export replaces the destination directory, leaving the build path valid.
            QDir outputRoot(root);
            QVERIFY(outputRoot.rename("export", "previous-export"));
            QVERIFY(outputRoot.mkdir("export"));
            QVERIFY(reopenExample(w, root.filePath("project")));
            QCOMPARE(w.findChild<QLineEdit *>("buildDirectoryEdit")->text(), root.filePath("build"));
            QVERIFY(w.findChild<QLineEdit *>("exportTargetEdit")->text().isEmpty());
            QCOMPARE(status->text(), MainWindow::tr("Choose a new empty export folder in Output settings before exporting again."));
        } else {
            // A recorded acceptance cannot vouch for a later manual edit.
            QFile changed(root.filePath("workspace/generated-project/src/modules/compute/implementation/compute.cpp"));
            QVERIFY(changed.open(QIODevice::Append));
            const QByteArray edit = "\n// local changes\n";
            QCOMPARE(changed.write(edit), edit.size());
            changed.close();
            QVERIFY(reopenExample(w, root.filePath("project")));
            QVERIFY(!status->text().contains("2/2"));
            QVERIFY(EditorFixture::read(changed.fileName()).endsWith(edit));
        }
        QCOMPARE(providerCalls, 0);
        QVERIFY(!w.isModified());
    }

    void offlineExampleRechecksOutputsAfterLoading()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        MainWindow window;
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        // Replace the directory in the load callback, before the initial compile starts.
        connect(&window, &MainWindow::v2LoadFinished, &window, [&](bool ok) {
            QVERIFY(ok);
            auto root = QFileInfo(window.projectDirectory()).absoluteDir();
            QVERIFY(root.rename("build", "original-build"));
            QVERIFY(root.mkdir("build"));
        }, Qt::SingleShotConnection);
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        const auto root = QFileInfo(window.projectDirectory()).absoluteDir();
        QCOMPARE(window.findChild<QLineEdit *>("workspacePathEdit")->text(), root.filePath("workspace"));
        QVERIFY(window.findChild<QLineEdit *>("buildDirectoryEdit")->text().isEmpty());
        QCOMPARE(window.findChild<QLineEdit *>("exportTargetEdit")->text(), root.filePath("export"));
        QVERIFY(QDir(root.filePath("build")).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System));
        QVERIFY(ReviewStore::loadLatest(root.filePath("workspace"), "compute").has_value());
        auto *review = window.findChild<QAction *>("reviewExampleComputeAction");
        QVERIFY(review && review->isVisible() && review->isEnabled());
        auto *status = window.findChild<QLabel *>("v2OperationStatus");
        const auto warning = status->text();
        QVERIFY(!warning.isEmpty());
        review->trigger();
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        auto *accept = dialog->findChild<QPushButton *>("acceptCandidateButton");
        QVERIFY(accept && accept->isEnabled());
        accept->click();
        dialog->reject();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QCOMPARE(status->text(), warning);
        QVERIFY(reopenExample(window, root.filePath("project")));
        QCOMPARE(status->text(), warning);
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(parent.path());
        QCOMPARE(status->text(), warning);
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(root.filePath("workspace"));
        window.findChild<QLineEdit *>("buildDirectoryEdit")->setText(root.filePath("original-build"));
        auto *result = window.findChild<QAction *>("reviewExampleResultAction");
        QVERIFY(result && result->isEnabled());
        result->trigger();
        dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        dialog->reject();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(status->text().contains("1/2"));
        result->trigger();
        dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        auto *reject = dialog->findChild<QPushButton *>("rejectCandidateButton");
        QVERIFY(reject && reject->isEnabled());
        reject->click();
        dialog->reject();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(!status->text().contains("1/2"));
    }

    void savingExampleAsOrdinaryProjectClearsPaths()
    {
        QTemporaryDir parent, target;
        QVERIFY(parent.isValid() && target.isValid());
        int requests = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *owner) {
            return new CountingClient(requests, owner);
        });
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.takeFirst().first().toBool());
        const auto fields = {"workspacePathEdit", "buildDirectoryEdit", "exportTargetEdit"};
        for (auto name : fields)
            QVERIFY(!window.findChild<QLineEdit *>(name)->text().isEmpty());
        QSignalSpy saved(&window, &MainWindow::v2SaveAsFinished);
        QVERIFY(window.saveProjectAs(target.path()));
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
        QVERIFY(saved.first().first().toBool());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        QCOMPARE(window.projectDirectory(), target.path());
        for (auto name : fields)
            QVERIFY(window.findChild<QLineEdit *>(name)->text().isEmpty());
        QVERIFY(window.isV2GenerationAvailable());
        auto *plan = window.findChild<QAction *>("generationPlanAction");
        QVERIFY(plan && plan->isVisible() && plan->isEnabled());
        QCOMPARE(requests, 0);
    }

    void reopeningExampleWithoutManifestDoesNotPrepareReviews()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        const auto paths = EditorExample::create(parent.path());
        QVERIFY(paths.has_value());
        int requests = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *owner) {
            return new CountingClient(requests, owner);
        });
        QVERIFY(reopenExample(window, paths->project));
        for (auto name : {"workspacePathEdit", "buildDirectoryEdit", "exportTargetEdit"})
            QVERIFY(window.findChild<QLineEdit *>(name)->text().isEmpty());
        const auto status = window.findChild<QLabel *>("v2OperationStatus")->text();
        QVERIFY2(status.contains("offline review", Qt::CaseInsensitive), qPrintable(status));
        QVERIFY(!window.findChild<QAction *>("reviewExampleComputeAction")->isVisible());
        QVERIFY(!window.findChild<QAction *>("generationPlanAction")->isEnabled());
        QVERIFY(!window.isV2GenerationAvailable());
        QCOMPARE(requests, 0);
        for (const auto &path : {paths->workspace, paths->build, paths->exportDirectory})
            QVERIFY(QDir(path).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System));
    }

    void pairedExampleOutputsRequireOriginalDirectories()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        const auto example = EditorExample::create(parent.path());
        QVERIFY(example);
        QDir root = QFileInfo(example->project).absoluteDir();
        const auto marker = root.filePath(".qtblueprint-offline-example.json");
        const auto original = EditorFixture::read(marker);
        const auto check = [&](const QString &build, const QString &output) {
            const auto pair = EditorExample::pairedPaths(example->project);
            QVERIFY(pair);
            QCOMPARE(pair->workspace, example->workspace);
            QCOMPARE(EditorExample::pairedWorkspace(example->project), example->workspace);
            QCOMPARE(pair->build, build);
            QCOMPARE(pair->exportDirectory, output);
            QVERIFY(EditorExample::isOfflineDirectory(example->project));
        };
        check(example->build, example->exportDirectory);

        QFile existing(root.filePath("export/.keep"));
        QVERIFY(existing.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QCOMPARE(existing.write("preserve"), qint64(8));
        existing.close();
        check(example->build, {});
        QCOMPARE(EditorFixture::read(existing.fileName()), QByteArray("preserve"));
        QVERIFY(root.rename("export/.keep", "preserved"));
        check(example->build, example->exportDirectory);

        // Old markers identify only the project and workspace. Existing output
        // folders alone are insufficient, and reopening never upgrades metadata.
        auto record = QJsonDocument::fromJson(original).object();
        record.remove("build");
        record.remove("export");
        const auto legacy = WorkspaceIo::json(record);
        QFile file(marker);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(legacy), legacy.size());
        file.close();
        check({}, {});
        QCOMPARE(EditorFixture::read(marker), legacy);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(original), original.size());
        file.close();

        QVERIFY(root.rename("build", "old-build"));
        QVERIFY(root.mkdir("build"));
        check({}, example->exportDirectory);
        QVERIFY(root.rename("export", "old-export"));
        check({}, {});
        QVERIFY(!root.exists("export"));
        QVERIFY(QDir(example->build).isEmpty());
#ifdef Q_OS_WIN
        QCOMPARE(QProcess::execute("cmd.exe", {"/c", "mklink", "/J", QDir::toNativeSeparators(example->exportDirectory),
                                               QDir::toNativeSeparators(root.filePath("old-export"))}), 0);
#else
        QVERIFY(QFile::link(root.filePath("old-export"), example->exportDirectory));
#endif
        // The link resolves to the original identity but must not be restored.
        check({}, {});
        QCOMPARE(EditorFixture::read(marker), original);
    }

    void offlineExampleWithWindowsCredentialAfterRestart()
    {
#ifdef Q_OS_WIN
        const auto childId = QUuid::fromString(qEnvironmentVariable("BLUEPRINT_TEST_VAULT_ID"));
        const auto id = childId.isNull() ? QUuid::createUuid() : childId;
        const auto app = QStringLiteral("Restart-") + id.toString(QUuid::WithoutBraces);
        const auto windows = AiCredentialSource::WindowsCredential;
        const auto session = AiCredentialSource::Session;
        int requests = 0;
        auto factory = [&](const AiProviderSettings &, QObject *owner) {
            return new CountingClient(requests, owner);
        };

        if (!childId.isNull()) {
            // Only the random test application name crosses the process boundary.
            // Load the four persisted settings and resolve the credential afresh.
            QCoreApplication::setApplicationName(app);
            const QSettings persisted(QDir::current().filePath("restart.ini"), QSettings::IniFormat);
            const auto provider = AiProviderSettings::load(persisted);
            QCOMPARE(provider.credentialSource, windows);
            auto &fresh = AiCredentialStore::instance();
            QCOMPARE(fresh.key(windows, provider.endpoint), QByteArray("restart-key"));
            QVERIFY(fresh.key(session, provider.endpoint).isEmpty());
            QSettings local;
            QVERIFY(provider.save(local));
            QVERIFY(AiProviderSettings::load(local).credentialAvailable());
            MainWindow restarted(factory);
            QVERIFY(reopenExample(restarted, persisted.value("example").toString()));
            checkOfflineGeneration(restarted, requests);
            QCOMPARE(requests, 0);
            return;
        }

        struct TestTarget : AiCredentialStore {
            using AiCredentialStore::AiCredentialStore;
            unsigned long remove() { return writeWindows(std::nullopt); }
        } store(QCoreApplication::organizationName() + '/' + app + "/AI");
        const auto initial = store.status(windows);
        if (initial.error) QSKIP("Windows credential set unavailable for this logon");
        QVERIFY(!initial.present);
        const auto cleanup = qScopeGuard([&] { store.remove(); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("restart.ini"), QSettings::IniFormat);
        AiProviderSettings provider;
        provider.credentialSource = session;
        QCOMPARE(store.save(settings, provider, QByteArray("volatile-key")).failure, AiCredentialStore::Failure::None);
        QCOMPARE(store.key(session, provider.endpoint), QByteArray("volatile-key"));
        provider.credentialSource = windows;
        QCOMPARE(store.save(settings, provider, QByteArray("first-key")).failure, AiCredentialStore::Failure::None);
        QCOMPARE(store.key(windows, provider.endpoint), QByteArray("first-key"));
        QCOMPARE(store.save(settings, provider, QByteArray("restart-key")).failure, AiCredentialStore::Failure::None);
        {
            MainWindow first(factory);
            first.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
            QSignalSpy compiled(&first, &MainWindow::v2CompileFinished);
            first.openOfflineExample(dir.path());
            QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
            QVERIFY(compiled.first().first().toBool());
            checkOfflineGeneration(first, requests);
            settings.setValue("example", first.projectDirectory());
            settings.sync();
        }
        QCOMPARE(requests, 0);
        QProcess child;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.remove("BLUEPRINT_AI_API_KEY");
        environment.insert("BLUEPRINT_TEST_VAULT_ID", id.toString());
        child.setWorkingDirectory(dir.path());
        child.setProcessEnvironment(environment);
        child.start(QCoreApplication::applicationFilePath(),
                    {"offlineExampleWithWindowsCredentialAfterRestart", "-o", "reopen.txt,txt"});
        QVERIFY(child.waitForFinished(90000));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        const auto report = EditorFixture::read(dir.filePath("reopen.txt"));
        QVERIFY2(child.exitCode() == 0 && report.contains("0 failed, 0 skipped"), report.constData());
        QCOMPARE(store.save(settings, provider, QByteArray{}).failure, AiCredentialStore::Failure::None);
        QVERIFY(!store.status(windows).present);
        QCOMPARE(store.remove(), 0ul);
#else
        QSKIP("Windows Credential Manager integration requires Windows");
#endif
    }

    void offlineExampleSurvivesReopenAndWorkspaceChanges_data()
    {
        QTest::addColumn<bool>("legacy");
        QTest::newRow("current") << false;
        QTest::newRow("legacy-without-marker") << true;
    }

    void offlineExampleSurvivesReopenAndWorkspaceChanges()
    {
        QFETCH(bool, legacy);
        QTemporaryDir parent, ordinaryProject, ordinaryWorkspace;
        QVERIFY(parent.isValid() && ordinaryProject.isValid() && ordinaryWorkspace.isValid());
        int requests = 0;
        auto factory = [&](const AiProviderSettings &, QObject *owner) {
            return new CountingClient(requests, owner);
        };
        QString project, workspace, reviewId;
        QByteArray manifestBytes;
        const QByteArray userCode = "// locally edited implementation\n";
        const QString implementation = "generated-project/src/modules/compute/implementation/compute.cpp";
        {
            MainWindow first(factory);
            first.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
            QSignalSpy compiled(&first, &MainWindow::v2CompileFinished);
            first.openOfflineExample(parent.path());
            QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
            QVERIFY(compiled.first().first().toBool());
            project = first.projectDirectory();
            workspace = first.findChild<QLineEdit *>("workspacePathEdit")->text();
            manifestBytes = EditorFixture::read(QDir(workspace).filePath("generation-manifest.json"));
            if (legacy) {
                const auto root = QFileInfo(project).absoluteDir();
                QCOMPARE(QFileInfo(root.path()).absolutePath(), parent.path());
                QVERIFY(QFile::remove(root.filePath(".qtblueprint-offline-example.json")));
                QJsonObject manifest;
                QString error;
                QVERIFY2(WorkspaceIo::loadManifest(workspace, manifest, &error), qPrintable(error));
                const auto batches = manifest.value("batches").toObject();
                for (auto id : {QStringLiteral("compute"), QStringLiteral("result")}) {
                    const auto batch = batches.value("example_" + id).toObject();
                    QCOMPARE(batch.value("nodeId").toString(), id);
                    QCOMPARE(batch.value("model").toString(), QStringLiteral("offline-example"));
                }
            }
            const auto review = ReviewStore::loadLatest(workspace, "compute");
            QVERIFY(review.has_value());
            reviewId = review->id;
            QFile localFile(QDir(workspace).filePath(implementation));
            QVERIFY(QDir().mkpath(QFileInfo(localFile).absolutePath()));
            QVERIFY(localFile.open(QIODevice::WriteOnly));
            QCOMPARE(localFile.write(userCode), userCode.size());
            localFile.close();
            checkOfflineGeneration(first, requests);

            if (legacy) {
                const auto root = QFileInfo(project).absoluteDir();
                for (const auto &name : {QStringLiteral("blueprint.json"), QStringLiteral("trust.json")}) {
                    QFile file(name == "trust.json" ? root.filePath(name) : QDir(project).filePath(name));
                    const auto bytes = EditorFixture::read(EditorFixture::path(name));
                    QVERIFY(!bytes.isEmpty());
                    QVERIFY(file.open(QIODevice::WriteOnly));
                    QCOMPARE(file.write(bytes), bytes.size());
                }
                QVERIFY(EditorExample::matchesSourceDigest(WorkspaceIo::sha256(
                    EditorFixture::read(QDir(project).filePath("blueprint.json")))));
            }
            MainWindow second(factory);
            // Switching projects must not carry existing build/export targets
            // into an offline example, even if its old marker lacks their IDs.
            QVERIFY(EditorFixture::install(second, ordinaryProject.path()));
            QVERIFY(second.createOutputFolders(parent.path()));
            QVERIFY(!second.findChild<QLineEdit *>("exportTargetEdit")->text().isEmpty());
            QVERIFY(reopenExample(second, project));
            if (legacy) {
                QCOMPARE(EditorFixture::read(QDir(project).filePath("blueprint.json")),
                         EditorFixture::read(EditorFixture::path("blueprint.json")));
                QCOMPARE(EditorFixture::read(QFileInfo(project).absoluteDir().filePath("trust.json")),
                         EditorFixture::read(EditorFixture::path("trust.json")));
            }
            auto *path = second.findChild<QLineEdit *>("workspacePathEdit");
            QCOMPARE(path->text(), workspace);
            const auto root = QFileInfo(project).absoluteDir();
            QCOMPARE(second.findChild<QLineEdit *>("buildDirectoryEdit")->text(),
                     legacy ? QString() : root.filePath("build"));
            QCOMPARE(second.findChild<QLineEdit *>("exportTargetEdit")->text(),
                     legacy ? QString() : root.filePath("export"));
            if (legacy)
                QVERIFY(!second.findChild<QLabel *>("v2OperationStatus")->text().isEmpty());
            checkOfflineGeneration(second, requests);
            path->setText(ordinaryWorkspace.path());
            checkOfflineGeneration(second, requests);
            QVERIFY(QDir(ordinaryWorkspace.path()).isEmpty());

            // Identical Blueprint bytes in an ordinary project are eligible for AI.
            QVERIFY(EditorFixture::open(second, ordinaryProject.path()));
            QVERIFY(second.findChild<QLineEdit *>("buildDirectoryEdit")->text().isEmpty());
            QVERIFY(second.findChild<QLineEdit *>("exportTargetEdit")->text().isEmpty());
            path->setText(workspace);
            QVERIFY(second.findChild<QAction *>("prepareOutputAction")->isEnabled());
            checkOfflineGeneration(second, requests);
            path->setText(ordinaryWorkspace.path());
            QVERIFY(EditorFixture::selectNode(second, 1));
            QVERIFY(second.isV2GenerationAvailable());
            QVERIFY(second.findChild<QAction *>("generateSelectedNodeAction")->isEnabled());
        }

        QSettings().clear();
        QFile source(QDir(project).filePath("blueprint.json"));
        const auto edited = EditorFixture::read(source.fileName()) + "\n  \n";
        QVERIFY(source.open(QIODevice::WriteOnly));
        QCOMPARE(source.write(edited), edited.size());
        source.close();
        MainWindow restarted(factory);
        QVERIFY(reopenExample(restarted, project));
        const auto root = QFileInfo(project).absoluteDir();
        QCOMPARE(restarted.findChild<QLineEdit *>("buildDirectoryEdit")->text(),
                 legacy ? QString() : root.filePath("build"));
        QCOMPARE(restarted.findChild<QLineEdit *>("exportTargetEdit")->text(),
                 legacy ? QString() : root.filePath("export"));
        restarted.findChild<QLineEdit *>("workspacePathEdit")->setText(ordinaryWorkspace.path());
        checkOfflineGeneration(restarted, requests);
        QCOMPARE(EditorFixture::read(source.fileName()), edited);
        QCOMPARE(EditorFixture::read(QDir(workspace).filePath("generation-manifest.json")), manifestBytes);
        QCOMPARE(EditorFixture::read(QDir(workspace).filePath(implementation)), userCode);
        const auto preserved = ReviewStore::loadLatest(workspace, "compute");
        QVERIFY(preserved.has_value());
        QCOMPARE(preserved->id, reviewId);
        QCOMPARE(requests, 0);
    }

    void offlineProjectBlocksRetryOfOrdinaryReview()
    {
        QTemporaryDir parent, workspace;
        QVERIFY(parent.isValid() && workspace.isValid());
        int requests = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *owner) {
            return new CountingClient(requests, owner);
        });
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY(compiled.first().first().toBool());
        auto *path = window.findChild<QLineEdit *>("workspacePathEdit");
        const auto example = ReviewStore::loadLatest(path->text(), "compute");
        QVERIFY(example.has_value());

        // A pending submission with a normal generation ID bypasses the bundled
        // candidate check and exercises the project-level regeneration guard.
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QString error;
        const auto ws = workspace.path();
        QVERIFY2(ProjectScaffolder::createRuntime(plan->document, ws, &error), qPrintable(error));
        const GenerationResult result{"compute", "ordinary candidate",
            {GeneratedFile{"src/modules/compute/implementation/compute.cpp", {}, "// pending\n"}}};
        QVERIFY2(GenerationService::persistCandidate(ws, "initial_gen", result, "test-model", "prompt", &error),
                 qPrintable(error));
        auto session = ReviewStore::openInitial(ws, "initial_gen", result, example->sourceIdentity, &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        const auto file = session->versions.last().files.first();
        const ReviewAnchor anchor{"initial_gen", file.relativePath, file.candidateSha256, 1, 1};
        QVERIFY2(ReviewStore::saveComment(ws, *session, anchor, "Please revise", {}, &error), qPrintable(error));
        QVERIFY2(ReviewStore::submit(ws, *session, &error), qPrintable(error));

        path->setText(ws);
        QVERIFY(EditorFixture::selectNode(window, 1));
        window.findChild<QAction *>("resumeReviewAction")->trigger();
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        QVERIFY(dialog->findChild<QWidget *>("reviewCommentsPanel")->isHidden());
        auto *retry = dialog->findChild<QPushButton *>("retryRegenerationButton");
        QVERIFY(retry && !retry->isEnabled());
        retry->clicked();
        QVERIFY(!dialog->isRegenerating());
        QCOMPARE(requests, 0);
        QVERIFY2(ReviewStore::verifySubmission(ws, *session, &error), qPrintable(error));
        dialog->reject();
    }

    void legacyFilesCannotBeReplaced()
    {
        QTemporaryDir project, old;
        const QByteArray raw = R"({"schemaVersion":1,"projectId":"old","projectName":"Legacy","target":"qt6-widgets-cpp17-cmake","nodes":[],"edges":[]})";
        QFile file(old.filePath("blueprint.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(raw), raw.size());
        file.close();
        QFile layout(old.filePath("layout.json"));
        QVERIFY(layout.open(QIODevice::WriteOnly));
        QCOMPARE(layout.write("saved-layout"), 12);
        layout.close();
        MainWindow w;
        QVERIFY(EditorFixture::install(w, project.path()));
        const auto initial = w.v2AcceptedSourceText();
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(old.path());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
        QVERIFY(!loaded.first().first().toBool());
        QCOMPARE(w.v2AcceptedSourceText(), initial);
        QVERIFY(EditorFixture::removeEdge(w));
        const auto draft = w.v2AcceptedSourceText();
        QSignalSpy saved(&w, &MainWindow::v2SaveAsFinished);
        QVERIFY(w.saveProjectAs(old.path()));
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
        QVERIFY(!saved.first().first().toBool());
        QCOMPARE(w.v2AcceptedSourceText(), draft);
        QVERIFY(w.canUndoV2());
        QCOMPARE(EditorFixture::read(file.fileName()), raw);
        QCOMPARE(EditorFixture::read(layout.fileName()), QByteArray("saved-layout"));
    }

    void keyboardUndoRedoSaveReopen()
    {
        QTemporaryDir project;
        MainWindow w;
        w.show();
        QVERIFY(EditorFixture::install(w, project.path()));
        const auto initial = w.v2AcceptedSourceText();
        QVERIFY(EditorFixture::removeEdge(w));
        const auto draft = w.v2AcceptedSourceText();
        QVERIFY(initial != draft);
        auto *canvas = w.v2View()->graphicsView();
        w.activateWindow();
        canvas->setFocus();
        QApplication::processEvents();
        QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.v2AcceptedSourceText(), initial);
        QTest::keyClick(canvas, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(w.v2AcceptedSourceText(), draft);
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QTest::keyClick(canvas, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
        QVERIFY(saved.first().first().toBool());
        QVERIFY(!w.canUndoV2());
        QVERIFY(w.close());
        MainWindow next;
        next.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
        QSignalSpy opened(&next, &MainWindow::v2LoadFinished);
        next.openV2Project(project.path(), EditorFixture::path("trust.json"));
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 30000);
        QVERIFY(opened.first().first().toBool());
        QCOMPARE(next.v2AcceptedSourceText(), draft);
        QVERIFY(!next.isModified());
    }
private:
    QList<QUrl> m_openedDirectories;
    QTemporaryDir m_settings;
};

QTEST_MAIN(BlueprintPersistenceTest)
#include "tst_blueprint_persistence.moc"
