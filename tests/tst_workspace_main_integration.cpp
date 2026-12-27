#include "app/main_window.h"
#include "app/candidate_review_dialog.h"
#include "editor_fixture.h"
#include "app/workspace_browser_widget.h"
#include "ai/ai_client.h"

#include "blueprint/blueprint_validator.h"
#include "generation/project_scaffolder.h"
#include "workspace/build_service.h"

#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QDockWidget>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeySequence>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTimer>
#include <QtTest>
#include <utility>

namespace {
class DeferredClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    AiRequest request;
    void generate(const AiRequest &value) override { request = value; }
    void reply()
    {
        emit responseReady(request.requestId,
            R"({"nodeId":"compute","summary":"done","files":[{"path":"src/modules/compute/implementation/worker.cpp","content":"// candidate"}]})");
    }
};

// Exercise the real modal dialogs, including a second unsaved-owner prompt.
class PromptAnswers final
{
public:
    explicit PromptAnswers(QVector<QMessageBox::ButtonRole> answers) : m_answers(std::move(answers))
    {
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box || box == m_last) return;
            m_last = box;
            prompts.append(box->objectName().isEmpty()
                ? qobject_cast<WorkspaceBrowserWidget *>(box->parentWidget())
                    ? QStringLiteral("source") : QStringLiteral("message")
                : box->objectName());
            const auto role = m_next < m_answers.size() ? m_answers.at(m_next++) : QMessageBox::RejectRole;
            for (auto *button : box->buttons()) {
                if (box->buttonRole(button) == role) { button->click(); return; }
            }
            box->reject();
        });
        m_timer.start();
    }
    QStringList prompts;
private:
    QTimer m_timer;
    QPointer<QMessageBox> m_last;
    QVector<QMessageBox::ButtonRole> m_answers;
    qsizetype m_next = 0;
};

QByteArray readBytes(const QString &path)
{
    if (path.isEmpty()) return {};
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
QMap<QString, QByteArray> workspaceFiles(const QString &workspace)
{
    QMap<QString, QByteArray> files;
    QDirIterator iterator(workspace, QDir::Files | QDir::Hidden | QDir::System,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        const auto path = iterator.next();
        files.insert(QDir(workspace).relativeFilePath(path), readBytes(path));
    }
    return files;
}
bool writeBytes(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}
QString canonicalDir(const QString &path)
{
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return QDir::cleanPath(QDir::fromNativeSeparators(canonical.isEmpty() ? path : canonical));
}
QString writeFakeCmake(const QString &directory, const QString &name, int exitCode, const QString &markerFile = {})
{
#ifdef Q_OS_WIN
    const QString path = QDir(directory).filePath(name + QStringLiteral(".cmd"));
    QByteArray script = "@echo off\r\n";
    if (!markerFile.isEmpty())
        script += "echo ran>\"" + QDir::toNativeSeparators(markerFile).toUtf8() + "\"\r\n";
    script += "exit /b " + QByteArray::number(exitCode) + "\r\n";
    return writeBytes(path, script) ? path : QString();
#else
    const QString path = QDir(directory).filePath(name + QStringLiteral(".sh"));
    QByteArray script = "#!/bin/sh\n";
    if (!markerFile.isEmpty())
        script += "echo ran > \"" + markerFile.toUtf8() + "\"\n";
    script += "exit " + QByteArray::number(exitCode) + "\n";
    if (!writeBytes(path, script)) return {};
    QFile file(path);
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner))
        return {};
    return path;
#endif
}
bool writeFakeQtKit(const QString &kitRoot)
{
    QByteArray pe(0x60, '\0');
    pe[0] = 'M';
    pe[1] = 'Z';
    const quint32 peOffset = 0x40;
    pe[0x3C] = char(peOffset);
    pe[peOffset] = 'P';
    pe[peOffset + 1] = 'E';
    pe[peOffset + 4] = char(0x64);
    pe[peOffset + 5] = char(0x86);
    return writeBytes(kitRoot + QStringLiteral("/lib/cmake/Qt6/Qt6Config.cmake"),
                      "set(Qt6_VERSION \"6.9.3\")\n")
        && writeBytes(kitRoot + QStringLiteral("/lib/cmake/Qt6Widgets/Qt6WidgetsConfig.cmake"),
                      "# synthetic test kit\n")
        && writeBytes(kitRoot + QStringLiteral("/bin/Qt6Core.dll"), pe)
        && QDir().mkpath(kitRoot + QStringLiteral("/plugins/platforms"));
}
bool writeRecordedBuildArtifacts(const QString &workspace, const QString &buildDir, const QString &qt6Dir = {})
{
    const QString sourceDir = QDir::cleanPath(QDir(workspace).filePath(QStringLiteral("generated-project")));
    QByteArray cache;
    cache += "CMAKE_HOME_DIRECTORY:INTERNAL=" + sourceDir.toUtf8() + "\n";
    cache += "CMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\n";
    cache += "CMAKE_GENERATOR:INTERNAL=Ninja\n";
    cache += "CMAKE_BUILD_TYPE:STRING=Release\n";
    if (!qt6Dir.isEmpty())
        cache += "Qt6_DIR:PATH=" + qt6Dir.toUtf8() + "\n";
    if (!writeBytes(QDir(buildDir).filePath(QStringLiteral("CMakeCache.txt")), cache))
        return false;
#ifdef Q_OS_WIN
    const QString binaryPath = QDir(buildDir).filePath(QStringLiteral("generated_app.exe"));
#else
    const QString binaryPath = QDir(buildDir).filePath(QStringLiteral("generated_app"));
#endif
    QFile::remove(binaryPath);
    if (!QFile::copy(QCoreApplication::applicationFilePath(), binaryPath))
        return false;
#ifndef Q_OS_WIN
    QFile binary(binaryPath);
    if (!binary.setPermissions(binary.permissions() | QFileDevice::ExeOwner))
        return false;
#endif
    return true;
}
WorkspaceBrowserWidget *browser(MainWindow &window)
{
    return window.findChild<WorkspaceBrowserWidget *>();
}
QPlainTextEdit *sourceEditor(MainWindow &window)
{
    return window.findChild<QPlainTextEdit *>("workspacePreview");
}
void prepare(MainWindow &window, const QString &project, const QString &workspace)
{
    QVERIFY(EditorFixture::install(window, project));
    const auto plan = EditorFixture::runtimePlan();
    QVERIFY(plan.has_value());
    QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspace));
    QVERIFY(writeBytes(workspace + "/generated-project/src/user.cpp", "// original\n"));
    window.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace);
    QVERIFY(browser(window)->setWorkspacePath(workspace));
    browser(window)->openFile("src/user.cpp");
    // A loaded blueprint locks source editing. Inject a residual document change
    // to verify both owners still protect a pending draft during transitions.
    QVERIFY(sourceEditor(window)->isReadOnly());
    window.findChild<QDockWidget *>("workspaceEditorDock")->show();
    window.show();
    QApplication::processEvents();
    sourceEditor(window)->moveCursor(QTextCursor::End);
    sourceEditor(window)->insertPlainText("// unsaved source\n");
    QVERIFY(browser(window)->hasUnsavedChanges());
}
void startGeneration(MainWindow &window)
{
    QVERIFY(EditorFixture::selectNode(window, 1));
    auto *action = window.findChild<QAction *>("generateSelectedNodeAction");
    QVERIFY(action && action->isEnabled());
    action->trigger();
    QCOMPARE(window.findChild<GenerationController *>()->state(), GenerationController::State::Generating);
}
void verifySource(MainWindow &window, const QString &workspace, const QString &text)
{
    QCOMPARE(browser(window)->workspacePath(), workspace);
    QCOMPARE(window.findChild<QLineEdit *>("workspacePathEdit")->text(), workspace);
    QCOMPARE(sourceEditor(window)->toPlainText(), text);
    QVERIFY(browser(window)->hasUnsavedChanges());
    QVERIFY(window.findChild<QLabel *>("workspaceCurrentPath")->text().contains("src/user.cpp"));
}
}

class WorkspaceMainIntegrationTest final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("WorkspaceMainIntegrationTests");
        QCoreApplication::setApplicationName("WorkspaceMainIntegrationTests");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }
    void init() { QSettings().clear(); }

    void blueprintCancelDoesNotOfferOrDiscardSource()
    {
        QTemporaryDir project, workspace;
        MainWindow window;
        prepare(window, project.path(), workspace.path());
        window.v2View()->setLayoutModified(true);
        window.v2View()->layoutChanged();
        QVERIFY(window.isV2LayoutModified());
        const auto document = window.v2AcceptedSourceText();
        const auto layout = window.v2View()->exportLayout().positions;
        const QString source = sourceEditor(window)->toPlainText();
        PromptAnswers answers({QMessageBox::RejectRole, QMessageBox::DestructiveRole});
        QVERIFY(!window.close());
        QCOMPARE(answers.prompts, QStringList{"unsavedBlueprintChangesDialog"});
        QVERIFY(window.isVisible());
        QCOMPARE(window.v2AcceptedSourceText(), document);
        QCOMPARE(window.v2View()->exportLayout().positions, layout);
        QVERIFY(window.isModified());
        verifySource(window, workspace.path(), source);
        QCOMPARE(readBytes(workspace.filePath("generated-project/src/user.cpp")), QByteArray("// original\n"));
    }

    void sourceCancelAfterBlueprintDiscardPreservesGenerationAndBothOwners()
    {
        QTemporaryDir project, workspace;
        QPointer<DeferredClient> client;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            client = new DeferredClient(parent); return client.data();
        });
        prepare(window, project.path(), workspace.path());
        startGeneration(window);
        window.v2View()->setLayoutModified(true);
        window.v2View()->layoutChanged();
        QVERIFY(window.isV2LayoutModified());
        const auto document = window.v2AcceptedSourceText();
        const auto layout = window.v2View()->exportLayout().positions;
        const bool history = window.canUndoV2();
        const QString source = sourceEditor(window)->toPlainText();
        PromptAnswers answers({QMessageBox::DestructiveRole, QMessageBox::RejectRole});
        QVERIFY(!window.close());
        QCOMPARE(answers.prompts, (QStringList{"unsavedBlueprintChangesDialog", "source"}));
        QVERIFY(window.isVisible());
        QCOMPARE(window.v2AcceptedSourceText(), document);
        QCOMPARE(window.v2View()->exportLayout().positions, layout);
        QCOMPARE(window.canUndoV2(), history);
        QVERIFY(window.isModified());
        verifySource(window, workspace.path(), source);
        QCOMPARE(window.findChild<GenerationController *>()->state(), GenerationController::State::Generating);
        QVERIFY(client);
    }

    void acceptedCloseDismissesReviewWithoutWritingCandidates()
    {
        QTemporaryDir project, workspace;
        QPointer<DeferredClient> client;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            client = new DeferredClient(parent); return client.data();
        });
        prepare(window, project.path(), workspace.path());
        startGeneration(window);
        QVERIFY(client);
        client->reply();
        auto *controller = window.findChild<GenerationController *>();
        QCOMPARE(controller->state(), GenerationController::State::Success);
        QPointer<CandidateReviewDialog> review = window.findChild<CandidateReviewDialog *>();
        QVERIFY(review && review->isVisible());
        const auto batch = *controller->candidateBatch();
        const QString candidatePath = workspace.path() + "/candidates/" + batch.generationId
            + "/compute/src/modules/compute/implementation/worker.cpp";
        const auto candidate = readBytes(candidatePath);
        const auto manifest = readBytes(workspace.filePath("generation-manifest.json"));
        QVERIFY(!candidate.isEmpty());
        window.v2View()->setLayoutModified(true);
        window.v2View()->layoutChanged();
        QVERIFY(window.isV2LayoutModified());
        PromptAnswers answers({QMessageBox::DestructiveRole, QMessageBox::DestructiveRole});
        QVERIFY(window.close());
        QCOMPARE(answers.prompts, (QStringList{"unsavedBlueprintChangesDialog", "source"}));
        QCOMPARE(controller->state(), GenerationController::State::Idle);
        QVERIFY(!controller->candidateBatch());
        QVERIFY(!review || !review->isVisible());
        QVERIFY(!browser(window)->hasUnsavedChanges());
        QCOMPARE(sourceEditor(window)->toPlainText(), QString("// original\n"));
        QCOMPARE(readBytes(candidatePath), candidate);
        QCOMPARE(readBytes(workspace.filePath("generation-manifest.json")), manifest);
        QTRY_VERIFY(!review);
    }

    void failedExplicitSourceSaveBlocksClose()
    {
        QTemporaryDir project, workspace;
        QPointer<DeferredClient> client;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            client = new DeferredClient(parent); return client.data();
        });
        prepare(window, project.path(), workspace.path());
        startGeneration(window);
        window.v2View()->setLayoutModified(true);
        window.v2View()->layoutChanged();
        QVERIFY(window.isV2LayoutModified());
        const QString source = sourceEditor(window)->toPlainText();
        // Protection changed after opening: saving must fail without relying on OS permissions.
        QVERIFY(writeBytes(workspace.filePath("generation-manifest.json"), "{}"));
        PromptAnswers answers({QMessageBox::DestructiveRole, QMessageBox::AcceptRole});
        QVERIFY(!window.close());
        QCOMPARE(answers.prompts, (QStringList{"unsavedBlueprintChangesDialog", "source"}));
        QVERIFY(window.isVisible());
        QVERIFY(window.isModified());
        verifySource(window, workspace.path(), source);
        QCOMPARE(window.findChild<GenerationController *>()->state(), GenerationController::State::Generating);
        QCOMPARE(readBytes(workspace.filePath("generated-project/src/user.cpp")), QByteArray("// original\n"));
    }

    void explicitBlueprintSaveBeforeSourceCancel()
    {
        QTemporaryDir project, workspace;
        MainWindow window;
        prepare(window, project.path(), workspace.path());
        QVERIFY(EditorFixture::removeEdge(window));
        const auto draft = window.v2AcceptedSourceText();
        const auto source = sourceEditor(window)->toPlainText();
        PromptAnswers answers({QMessageBox::AcceptRole, QMessageBox::RejectRole});
        QVERIFY(!window.close());
        QTRY_COMPARE_WITH_TIMEOUT(answers.prompts.size(), 2, 30000);
        QVERIFY(window.isVisible());
        QVERIFY(!window.isV2SemanticModified());
        QCOMPARE(readBytes(project.filePath("blueprint.json")), draft.toUtf8());
        verifySource(window, workspace.path(), source);
    }

    void fileSaveAndAppearanceRespectDirtyOwners()
    {
        QTemporaryDir project, workspace;
        MainWindow window;
        prepare(window, project.path(), workspace.path());
        QVERIFY(window.findChild<QMenu *>("fileMenu"));
        auto *save = window.findChild<QAction *>("saveProjectAction");
        QVERIFY(save);
        QCOMPARE(save->shortcut(), QKeySequence(QKeySequence::Save));
        QVERIFY(window.findChild<QAction *>("newV2ProjectAction"));
        QVERIFY(window.findChild<QAction *>("openV2ProjectAction"));
        QVERIFY(window.findChild<QAction *>("saveProjectAsAction"));
        QVERIFY(window.findChild<QDockWidget *>("workspaceEditorDock"));
        QVERIFY(window.findChild<QAction *>("workspaceEditorAction"));
        QVERIFY(window.findChild<QPushButton *>("browseWorkspaceButton"));
        const QString source = sourceEditor(window)->toPlainText();
        QVERIFY(EditorFixture::removeEdge(window));
        const auto layout = window.v2View()->exportLayout().positions;
        QVERIFY(window.setLanguage("zh_CN"));
        window.setTheme(EditorTheme::Theme::Dark);
        QVERIFY(window.isModified());
        verifySource(window, workspace.path(), source);
        QVERIFY(window.setLanguage("en"));
        window.setTheme(EditorTheme::Theme::Light);
        QVERIFY(window.isModified());
        QCOMPARE(window.v2View()->exportLayout().positions, layout);
        verifySource(window, workspace.path(), source);
        // File Save, including its Ctrl+S binding, owns the blueprint only.
        window.activateWindow();
        sourceEditor(window)->setFocus();
        QApplication::processEvents();
        QTest::keyClick(sourceEditor(window), Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!window.isModified(), 30000);
        verifySource(window, workspace.path(), source);
        QCOMPARE(readBytes(workspace.filePath("generated-project/src/user.cpp")), QByteArray("// original\n"));
        QCOMPARE(readBytes(project.filePath("blueprint.json")), window.v2AcceptedSourceText().toUtf8());
        QVERIFY(!window.findChild<QPushButton *>("workspaceSaveButton")->isEnabled());
        QVERIFY(!browser(window)->saveCurrentFile());
        verifySource(window, workspace.path(), source);
        QCOMPARE(readBytes(workspace.filePath("generated-project/src/user.cpp")), QByteArray("// original\n"));
        QVERIFY(!window.isModified());
    }

    void buildConfigurationChangeRefreshesFailedBuildSummary()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString root = canonicalDir(temp.path());
        const QString projectDir = QDir(root).filePath(QStringLiteral("project"));
        const QString workspaceDir = QDir(root).filePath(QStringLiteral("workspace"));
        const QString buildDir = QDir(root).filePath(QStringLiteral("build"));
        QVERIFY(QDir().mkpath(projectDir));
        QVERIFY(QDir().mkpath(workspaceDir));
        QVERIFY(QDir().mkpath(buildDir));

        MainWindow window;
        QVERIFY(EditorFixture::install(window, projectDir));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspaceDir));

        auto *workspaceEdit = window.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"));
        auto *buildEdit = window.findChild<QLineEdit *>(QStringLiteral("buildDirectoryEdit"));
        auto *buildButton = window.findChild<QPushButton *>(QStringLiteral("buildProjectButton"));
        auto *diagnoseButton = window.findChild<QPushButton *>(QStringLiteral("diagnoseBuildButton"));
        auto *deployButton = window.findChild<QPushButton *>(QStringLiteral("deployProjectButton"));
        auto *configCombo = window.findChild<QComboBox *>(QStringLiteral("buildConfigurationCombo"));
        auto *summary = window.findChild<QLabel *>(QStringLiteral("buildProjectSummary"));
        QVERIFY(workspaceEdit && buildEdit && buildButton && diagnoseButton && deployButton && configCombo && summary);

        workspaceEdit->setText(workspaceDir);
        buildEdit->setText(buildDir);
        window.setBuildToolConfiguration(QDir(root).filePath(QStringLiteral("missing-cmake-tool")), {});
        window.show();
        QApplication::processEvents();

        buildButton->click();
        QTRY_VERIFY_WITH_TIMEOUT(!diagnoseButton->isHidden() && buildButton->isEnabled(), 15000);
        QVERIFY2(summary->text().contains(QStringLiteral("Diagnose the failure")), qPrintable(summary->text()));

        configCombo->setCurrentText(QStringLiteral("Debug"));
        QApplication::processEvents();
        QVERIFY(diagnoseButton->isHidden());
        QVERIFY2(!summary->text().contains(QStringLiteral("Diagnose the failure")), qPrintable(summary->text()));
        QVERIFY(!deployButton->isEnabled());
        QVERIFY(window.close());
    }

    void buildAndRunRecordFailureDoesNotLeakIntoNextNormalBuild()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString root = canonicalDir(temp.path());
        const QString projectDir = QDir(root).filePath(QStringLiteral("project"));
        const QString workspaceDir = QDir(root).filePath(QStringLiteral("workspace"));
        const QString buildDir = QDir(root).filePath(QStringLiteral("build"));
        const QString toolsDir = QDir(root).filePath(QStringLiteral("tools"));
        QVERIFY(QDir().mkpath(projectDir));
        QVERIFY(QDir().mkpath(workspaceDir));
        QVERIFY(QDir().mkpath(buildDir));
        QVERIFY(QDir().mkpath(toolsDir));

        const QString fakeCmake = writeFakeCmake(toolsDir, QStringLiteral("fake-cmake"), 0);
        QVERIFY(!fakeCmake.isEmpty());

        MainWindow window;
        QVERIFY(EditorFixture::install(window, projectDir));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspaceDir));

        auto *workspaceEdit = window.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"));
        auto *buildEdit = window.findChild<QLineEdit *>(QStringLiteral("buildDirectoryEdit"));
        auto *buildButton = window.findChild<QPushButton *>(QStringLiteral("buildProjectButton"));
        auto *buildAndRunButton = window.findChild<QPushButton *>(QStringLiteral("buildAndRunProjectButton"));
        auto *runAction = window.findChild<QAction *>(QStringLiteral("runGeneratedAction"));
        auto *buildLog = window.findChild<QPlainTextEdit *>(QStringLiteral("buildLog"));
        auto *buildService = window.findChild<BuildService *>();
        QVERIFY(workspaceEdit && buildEdit && buildButton && buildAndRunButton && runAction && buildLog && buildService);

        workspaceEdit->setText(workspaceDir);
        buildEdit->setText(buildDir);
        window.setBuildToolConfiguration(fakeCmake, {});
        window.show();
        QApplication::processEvents();

        // First build uses Build and Run, succeeds at the process level, but fails recordBuild
        // because no CMakeCache.txt or generated_app exists yet.
        QVERIFY(buildAndRunButton->isEnabled());
        buildAndRunButton->click();
        QTRY_VERIFY_WITH_TIMEOUT(!buildService->isRunning() && buildButton->isEnabled(), 15000);
        QVERIFY2(buildLog->toPlainText().contains(QStringLiteral("Run unavailable:")),
                 qPrintable(buildLog->toPlainText()));
        QVERIFY(!runAction->isEnabled());

        // Populate valid build outputs so the next build records cleanly, then trigger a normal Build.
        QVERIFY(writeRecordedBuildArtifacts(workspaceDir, buildDir));
        PromptAnswers runPrompts({QMessageBox::RejectRole});
        buildButton->click();
        QTRY_VERIFY_WITH_TIMEOUT(!buildService->isRunning() && buildButton->isEnabled(), 15000);
        QApplication::processEvents();
        QVERIFY(runAction->isEnabled());
        QVERIFY2(runPrompts.prompts.isEmpty(),
                 qPrintable(QStringLiteral("Unexpected run prompt(s): ") + runPrompts.prompts.join(',')));
        QVERIFY(window.close());
    }

    void asyncVcvarsFailureReenablesControlsAndBlocksCloseWhilePreparing()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString root = canonicalDir(temp.path());
        const QString projectDir = QDir(root).filePath(QStringLiteral("project"));
        const QString workspaceDir = QDir(root).filePath(QStringLiteral("workspace"));
        const QString buildDir = QDir(root).filePath(QStringLiteral("build"));
        const QString toolsDir = QDir(root).filePath(QStringLiteral("tools"));
        const QString qtKitRoot = QDir(root).filePath(QStringLiteral("Qt/6.9.3/msvc2022_64"));
        const QString ninjaExe = QDir(toolsDir).filePath(QStringLiteral("ninja.exe"));
        const QString vsRoot = QDir(root).filePath(QStringLiteral("vs"));
        const QString vcvarsPath = QDir(vsRoot).filePath(QStringLiteral("VC/Auxiliary/Build/vcvarsall.bat"));
        QVERIFY(QDir().mkpath(projectDir));
        QVERIFY(QDir().mkpath(workspaceDir));
        QVERIFY(QDir().mkpath(buildDir));
        QVERIFY(QDir().mkpath(toolsDir));

        const QString fakeCmake = writeFakeCmake(toolsDir, QStringLiteral("fake-cmake"), 0);
        QVERIFY(!fakeCmake.isEmpty());
        QVERIFY(writeFakeQtKit(qtKitRoot));
        QVERIFY(writeBytes(ninjaExe, "stub"));
#ifdef Q_OS_WIN
        QVERIFY(writeBytes(vcvarsPath, "@echo off\r\nping -n 2 127.0.0.1 >nul\r\necho simulated vcvars error 1>&2\r\nexit /b 1\r\n"));
#else
        QVERIFY(writeBytes(vcvarsPath, "exit 1\n"));
#endif

        MainWindow window;
        QVERIFY(EditorFixture::install(window, projectDir));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspaceDir));

        auto *workspaceEdit = window.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"));
        auto *buildEdit = window.findChild<QLineEdit *>(QStringLiteral("buildDirectoryEdit"));
        auto *cmakeEdit = window.findChild<QLineEdit *>(QStringLiteral("cmakeExecutableEdit"));
        auto *generatorEdit = window.findChild<QLineEdit *>(QStringLiteral("buildGeneratorEdit"));
        auto *qtEdit = window.findChild<QLineEdit *>(QStringLiteral("qtPrefixEdit"));
        auto *ninjaEdit = window.findChild<QLineEdit *>(QStringLiteral("ninjaExecutableEdit"));
        auto *vsEdit = window.findChild<QLineEdit *>(QStringLiteral("vsInstallationPathEdit"));
        auto *buildButton = window.findChild<QPushButton *>(QStringLiteral("buildProjectButton"));
        auto *detectButton = window.findChild<QPushButton *>(QStringLiteral("detectBuildEnvironmentButton"));
        auto *exportButton = window.findChild<QPushButton *>(QStringLiteral("exportProjectButton"));
        auto *openAction = window.findChild<QAction *>(QStringLiteral("openV2ProjectAction"));
        auto *saveAsAction = window.findChild<QAction *>(QStringLiteral("saveProjectAsAction"));
        auto *historyAction = window.findChild<QAction *>(QStringLiteral("projectHistoryAction"));
        auto *planAction = window.findChild<QAction *>(QStringLiteral("generationPlanAction"));
        auto *buildLog = window.findChild<QPlainTextEdit *>(QStringLiteral("buildLog"));
        QVERIFY(workspaceEdit && buildEdit && cmakeEdit && generatorEdit && qtEdit && ninjaEdit && vsEdit
                && buildButton && detectButton && exportButton && openAction && saveAsAction
                && historyAction && planAction && buildLog);

        workspaceEdit->setText(workspaceDir);
        buildEdit->setText(buildDir);
        cmakeEdit->setText(fakeCmake);
        generatorEdit->setText(QStringLiteral("Ninja"));
        qtEdit->setText(qtKitRoot);
        ninjaEdit->setText(ninjaExe);
        vsEdit->setText(vsRoot);
        window.show();
        QApplication::processEvents();

        QVERIFY(buildButton->isEnabled());
        buildButton->click();
#ifdef Q_OS_WIN
        QVERIFY(!buildButton->isEnabled());
        QVERIFY(!detectButton->isEnabled());
        QVERIFY(!exportButton->isEnabled());
        QVERIFY(!openAction->isEnabled());
        QVERIFY(!saveAsAction->isEnabled());
        QVERIFY(!historyAction->isEnabled());
        QVERIFY(!planAction->isEnabled());
        QVERIFY(!window.close());
        QVERIFY(window.isVisible());
#endif
        QTRY_VERIFY_WITH_TIMEOUT(buildButton->isEnabled(), 15000);
        QVERIFY(detectButton->isEnabled());
        QVERIFY(exportButton->isEnabled());
        QVERIFY(openAction->isEnabled());
        QVERIFY(saveAsAction->isEnabled());
        QVERIFY(historyAction->isEnabled());
        QVERIFY(planAction->isEnabled());
        QVERIFY2(buildLog->toPlainText().contains(QStringLiteral("Build request rejected:")),
                 qPrintable(buildLog->toPlainText()));
        QVERIFY(window.close());
    }

    void deploymentAndSaveAsEnforceOverlapAndTraversalGuards()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString root = canonicalDir(temp.path());
        const QString projectDir = QDir(root).filePath(QStringLiteral("project"));
        const QString otherProjectDir = QDir(root).filePath(QStringLiteral("other-project"));
        const QString workspaceDir = QDir(root).filePath(QStringLiteral("workspace"));
        const QString buildDir = QDir(root).filePath(QStringLiteral("build"));
        const QString deployDir = QDir(root).filePath(QStringLiteral("deploy-out"));
        const QString toolsDir = QDir(root).filePath(QStringLiteral("tools"));
        const QString qtKitRoot = QDir(root).filePath(QStringLiteral("Qt/6.9.3/msvc2022_64"));
        QVERIFY(QDir().mkpath(projectDir));
        QVERIFY(QDir().mkpath(otherProjectDir));
        QVERIFY(QDir().mkpath(workspaceDir));
        QVERIFY(QDir().mkpath(buildDir));
        QVERIFY(QDir().mkpath(deployDir));
        QVERIFY(QDir().mkpath(toolsDir));
        QVERIFY(writeBytes(QDir(otherProjectDir).filePath(QStringLiteral("blueprint.json")), "{}"));
        QVERIFY(writeFakeQtKit(qtKitRoot));

        const QString fakeCmake = writeFakeCmake(toolsDir, QStringLiteral("fake-cmake"), 0);
        QVERIFY(!fakeCmake.isEmpty());

        MainWindow window;
        QVERIFY(EditorFixture::install(window, projectDir));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, workspaceDir));
        QVERIFY(writeRecordedBuildArtifacts(workspaceDir, buildDir,
                                            qtKitRoot + QStringLiteral("/lib/cmake/Qt6")));

        auto *workspaceEdit = window.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"));
        auto *buildEdit = window.findChild<QLineEdit *>(QStringLiteral("buildDirectoryEdit"));
        auto *qtEdit = window.findChild<QLineEdit *>(QStringLiteral("qtPrefixEdit"));
        auto *deployEdit = window.findChild<QLineEdit *>(QStringLiteral("deployTargetEdit"));
        auto *buildButton = window.findChild<QPushButton *>(QStringLiteral("buildProjectButton"));
        auto *deployButton = window.findChild<QPushButton *>(QStringLiteral("deployProjectButton"));
        auto *buildLog = window.findChild<QPlainTextEdit *>(QStringLiteral("buildLog"));
        auto *buildService = window.findChild<BuildService *>();
        QVERIFY(workspaceEdit && buildEdit && qtEdit && deployEdit && buildButton && deployButton
                && buildLog && buildService);

        workspaceEdit->setText(workspaceDir);
        buildEdit->setText(buildDir);
        qtEdit->setText(qtKitRoot);
        window.setBuildToolConfiguration(fakeCmake, {});
        window.show();
        QApplication::processEvents();

        buildButton->click();
        QTRY_VERIFY_WITH_TIMEOUT(!buildService->isRunning() && deployButton->isEnabled(), 15000);

        PromptAnswers deployPrompts({QMessageBox::AcceptRole});

        // 1. Deployment inside the blueprint project directory must be rejected before confirmation.
        const QString projectDeploy = QDir(projectDir).filePath(QStringLiteral("deploy"));
        deployEdit->setText(projectDeploy);
        buildLog->clear();
        deployButton->click();
        QApplication::processEvents();
        QVERIFY(deployPrompts.prompts.isEmpty());
        QVERIFY2(buildLog->toPlainText().contains(QStringLiteral("blueprint project directory")),
                 qPrintable(buildLog->toPlainText()));
        QVERIFY(!QFileInfo::exists(projectDeploy));

        // 2. Deployment inside the workspace root must be rejected before confirmation.
        const QString workspaceDeploy = QDir(workspaceDir).filePath(QStringLiteral("deploy"));
        deployEdit->setText(workspaceDeploy);
        buildLog->clear();
        deployButton->click();
        QApplication::processEvents();
        QVERIFY(deployPrompts.prompts.isEmpty());
        QVERIFY2(buildLog->toPlainText().contains(QStringLiteral("outside the generated workspace")),
                 qPrintable(buildLog->toPlainText()));
        QVERIFY(!QFileInfo::exists(workspaceDeploy));

        // 3. Deployment into another blueprint project must be rejected.
        deployEdit->setText(otherProjectDir);
        buildLog->clear();
        deployButton->click();
        QApplication::processEvents();
        QVERIFY(deployPrompts.prompts.isEmpty());
        QVERIFY2(buildLog->toPlainText().contains(QStringLiteral("contains a blueprint project")),
                 qPrintable(buildLog->toPlainText()));

        // 4. Deployment path with parent-directory traversal must be rejected before cleanPath.
        deployEdit->setText(deployDir + QStringLiteral("/../outside-deploy"));
        buildLog->clear();
        deployButton->click();
        QApplication::processEvents();
        QVERIFY(deployPrompts.prompts.isEmpty());
        QVERIFY2(buildLog->toPlainText().contains(QStringLiteral("parent-directory traversal")),
                 qPrintable(buildLog->toPlainText()));

        // 5. Save As must reject directories overlapping the configured deployment target.
        deployEdit->setText(deployDir);
        QVERIFY(!window.saveProjectAs(deployDir));
        QVERIFY(!window.saveProjectAs(QDir(deployDir).filePath(QStringLiteral("nested"))));
        QVERIFY(window.close());
    }

private:
    QTemporaryDir m_settings;
};

QTEST_MAIN(WorkspaceMainIntegrationTest)
#include "tst_workspace_main_integration.moc"
