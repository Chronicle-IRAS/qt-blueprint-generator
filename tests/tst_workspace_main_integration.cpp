#include "app/main_window.h"
#include "app/candidate_review_dialog.h"
#include "editor_fixture.h"
#include "app/workspace_browser_widget.h"
#include "ai/ai_client.h"

#include "blueprint/blueprint_validator.h"
#include "generation/project_scaffolder.h"

#include <QAction>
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
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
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

private:
    QTemporaryDir m_settings;
};

QTEST_MAIN(WorkspaceMainIntegrationTest)
#include "tst_workspace_main_integration.moc"
