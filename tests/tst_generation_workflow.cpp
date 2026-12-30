#include "editor_fixture.h"
#include "app/main_window.h"
#include "app/candidate_review_dialog.h"
#include "app/generation_progress_widget.h"
#include "app/p2g_context.h"
#include "app/workspace_browser_widget.h"
#include "ai/fake_ai_client.h"
#include "generation/project_scaffolder.h"
#include "blueprint/blueprint_validator.h"
#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDirIterator>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QtTest>
#include <functional>

namespace {
class DeferredClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    AiRequest request;
    void generate(const AiRequest &value) override { request = value; }
};
QByteArray response()
{
    return "{\"nodeId\":\"compute\",\"summary\":\"done\",\"files\":[{\"path\":\"src/modules/compute/implementation/worker.cpp\",\"content\":\"// candidate\"}]}";
}
class SynchronousClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    void generate(const AiRequest &value) override { emit responseReady(value.requestId, response()); }
};
bool prepare(MainWindow &window, const QString &workspace)
{
    auto *directory = new QTemporaryDir;
    QObject::connect(&window, &QObject::destroyed, [directory] { delete directory; });
    window.show();
    if (!EditorFixture::install(window, directory->path())) return false;
    window.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace);
    return EditorFixture::selectNode(window, 1);
}
QByteArray readFile(const QString &path)
{
    QFile f(path); if (!f.open(QIODevice::ReadOnly)) return {}; return f.readAll();
}
bool writeFile(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QMap<QString, QByteArray> fileHashes(const QString &root)
{
    QMap<QString, QByteArray> hashes;
    QDirIterator files(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        hashes.insert(QDir(root).relativeFilePath(path), QCryptographicHash::hash(readFile(path), QCryptographicHash::Sha256));
    }
    return hashes;
}

// Records every provider request and lets the test reply or fail on demand.
class PlannedClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    struct Pending { QUuid id; QString nodeId; };
    QVector<Pending> pending;
    QStringList requestedNodes;
    void generate(const AiRequest &request) override
    {
        const QString node = request.prompt.contains("modules/compute/contract.h") ? "compute" : "result";
        requestedNodes.append(node);
        pending.append({request.requestId, node});
    }
    static QByteArray responseFor(const QString &node)
    {
        const QJsonObject root{
            {"nodeId", node}, {"summary", "done"},
            {"files", QJsonArray{QJsonObject{
                {"path", QStringLiteral("src/modules/%1/implementation/worker.cpp").arg(node)},
                {"content", QStringLiteral("// candidate ") + node}}}}};
        return QJsonDocument(root).toJson(QJsonDocument::Compact);
    }
    bool replyNext()
    {
        if (pending.isEmpty()) return false;
        const Pending next = pending.takeFirst();
        emit responseReady(next.id, responseFor(next.nodeId));
        return true;
    }
};

bool prepareIn(MainWindow &window, const QString &project, const QString &workspace)
{
    window.show();
    if (!EditorFixture::install(window, project)) return false;
    window.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace);
    return EditorFixture::selectNode(window, 1);
}

// Drives the modal generation plan dialog from a timer, like the other V2 GUI tests.
bool usePlanDialog(MainWindow &window, const std::function<void(QDialog *, QListWidget *, QPushButton *)> &interact,
                   QAbstractButton *trigger = nullptr)
{
    auto *action = window.findChild<QAction *>("generationPlanAction");
    if (trigger ? !trigger->isEnabled() : (!action || !action->isEnabled())) return false;
    bool handled = false;
    QObject lifetime;
    QTimer::singleShot(0, &lifetime, [&] {
        QPointer<QDialog> dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) dialog = window.findChild<QDialog *>("generationPlanDialog");
        if (!dialog) return;
        auto *nodes = dialog->findChild<QListWidget *>("generationPlanNodes");
        auto *start = dialog->findChild<QPushButton *>("startGenerationPlan");
        if (dialog->objectName() == "generationPlanDialog" && nodes && start) {
            handled = true;
            interact(dialog, nodes, start);
        }
        if (dialog && dialog->isVisible()) dialog->reject();
    });
    if (trigger) trigger->click();
    else action->trigger();
    return handled && !QTest::currentTestFailed();
}

QListWidgetItem *planItem(QListWidget *nodes, const QString &nodeId)
{
    for (int i = 0; i < nodes->count(); ++i)
        if (nodes->item(i)->data(Qt::UserRole).toString() == nodeId) return nodes->item(i);
    return nullptr;
}

QString previewContext(QDialog *dialog)
{
    auto *tabs = dialog->findChild<QTabWidget *>("generationPlanDetails");
    auto *preview = dialog->findChild<QPlainTextEdit *>("generationContextDetails");
    if (!tabs || !preview || !preview->isReadOnly()) return {};
    tabs->setCurrentWidget(preview);
    return preview->toPlainText();
}

bool acceptAndCloseReview(MainWindow &window)
{
    auto *dialog = window.findChild<CandidateReviewDialog *>();
    if (!dialog) return false;
    auto *list = dialog->findChild<QListWidget *>(QStringLiteral("candidateFiles"));
    auto *accept = dialog->findChild<QPushButton *>(QStringLiteral("acceptCandidateButton"));
    if (!list || !accept) return false;
    for (int index = 0; index < list->count(); ++index) {
        list->setCurrentRow(index);
        if (!accept->isEnabled()) return false;
        accept->click();
    }
    dialog->close();
    return true;
}

QString progressText(const MainWindow &window, const char *name)
{
    auto *widget = window.findChild<GenerationProgressWidget *>();
    auto *label = widget ? widget->findChild<QLabel *>(QString::fromLatin1(name)) : nullptr;
    return label ? label->text() : QString();
}

bool progressShown(const MainWindow &window, const char *name)
{
    auto *widget = window.findChild<GenerationProgressWidget *>();
    auto *label = widget ? widget->findChild<QPushButton *>(QString::fromLatin1(name)) : nullptr;
    return label && !label->isHidden() && label->isEnabled();
}

}

class GenerationWorkflowTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName("BlueprintWorkflowTests");
        QCoreApplication::setApplicationName("OfflineWorkflow");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }
    void init() { QSettings().clear(); }
    void generationActionIsRuntimeOnly()
    {
        MainWindow window;
        QVERIFY(window.setLanguage("en"));
        auto *runtime = window.findChild<QAction *>("generateSelectedNodeAction");
        auto *legacy = window.findChild<QAction *>("generateLegacyModuleAction");
        auto *ai = window.findChild<QMenu *>("aiMenu");
        auto *toolbar = window.findChild<QToolBar *>("blueprintToolbar");
        QVERIFY(runtime && ai && toolbar);
        QVERIFY(!legacy);
        QCOMPARE(runtime->text(), QString("Generate runtime module"));
        auto *plan = window.findChild<QAction *>("generationPlanAction");
        QVERIFY(plan);
        for (auto *action : {plan, runtime}) {
            auto *button = qobject_cast<QToolButton *>(toolbar->widgetForAction(action));
            QVERIFY(button);
            QCOMPARE(button->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
        }
        QCOMPARE(plan->iconText(), QString("Generation plan"));
        QCOMPARE(runtime->iconText(), QString("Generate selected"));
        QVERIFY(ai->actions().contains(runtime));
        QVERIFY(toolbar->actions().contains(runtime));
        QCOMPARE(toolbar->widgetForAction(runtime)->property("role").toString(), QString("primary"));
        QVERIFY(!runtime->isEnabled());
    }
    void browseCanceledOnFirstLaunchPreservesDefaultInput()
    {
        MainWindow window;
        window.show();
        auto *path = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *browse = window.findChild<QPushButton *>("browseWorkspaceButton");
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        QVERIFY(path && browse && browser);
        const QString inputBeforeDialog = path->text();
        QVERIFY(inputBeforeDialog.isEmpty());
        QVERIFY(browser->workspacePath().isEmpty());
        path->setFocus(); QApplication::processEvents();
        bool picked = false;
        QTimer::singleShot(0, &window, [&] {
            if (auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                picked = true;
                picker->reject();
            }
        });
        QTest::mouseClick(browse, Qt::LeftButton);
        QApplication::processEvents();
        QVERIFY(picked);
        QCOMPARE(path->text(), inputBeforeDialog);
        QVERIFY(browser->workspacePath().isEmpty());
    }
    void browseCanceledBeforeWorkspaceCommitPreservesPendingInput()
    {
        QTemporaryDir dir;
        MainWindow window;
        window.show();
        auto *path = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *browse = window.findChild<QPushButton *>("browseWorkspaceButton");
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        QVERIFY(path && browse && browser);
        QVERIFY(browser->workspacePath().isEmpty());
        path->setFocus(); QApplication::processEvents();
        path->setText(dir.path());
        bool picked = false;
        QString initialDirectory;
        QTimer::singleShot(0, &window, [&] {
            if (auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                picked = true;
                initialDirectory = picker->directory().absolutePath();
                picker->reject();
            }
        });
        QTest::mouseClick(browse, Qt::LeftButton);
        QApplication::processEvents();
        QVERIFY(picked);
        QCOMPARE(initialDirectory, dir.path());
        QCOMPARE(path->text(), dir.path());
        QVERIFY(browser->workspacePath().isEmpty());
        QVERIFY(QDir(dir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    }
    void browseWorkspaceUsesDirectoryDialogAndDirtyPreflight_data()
    {
        QTest::addColumn<bool>("dirty");
        QTest::addColumn<bool>("pendingPath");
        QTest::addColumn<bool>("acceptPicker");
        QTest::addColumn<int>("decision");
        QTest::addColumn<bool>("saveFailure");
        QTest::newRow("empty-chinese-directory") << false << false << true << int(QMessageBox::NoRole) << false;
        QTest::newRow("picker-cancel") << false << false << false << int(QMessageBox::NoRole) << false;
        QTest::newRow("dirty-picker-cancel") << true << false << false << int(QMessageBox::NoRole) << false;
        QTest::newRow("pending-dirty-picker-cancel") << true << true << false << int(QMessageBox::NoRole) << false;
        QTest::newRow("save") << true << false << true << int(QMessageBox::AcceptRole) << false;
        QTest::newRow("discard") << true << false << true << int(QMessageBox::DestructiveRole) << false;
        QTest::newRow("dirty-cancel") << true << false << true << int(QMessageBox::RejectRole) << false;
        QTest::newRow("pending-dirty-cancel") << true << true << true << int(QMessageBox::RejectRole) << false;
        QTest::newRow("save-failure") << true << false << true << int(QMessageBox::AcceptRole) << true;
    }
    void browseWorkspaceUsesDirectoryDialogAndDirtyPreflight()
    {
        QFETCH(bool, dirty);
        QFETCH(bool, pendingPath);
        QFETCH(bool, acceptPicker);
        QFETCH(int, decision);
        QFETCH(bool, saveFailure);
        QTemporaryDir dir;
        const QString first = dir.path() + "/first";
        const QString second = dir.path() + QString::fromUtf8("/中文空工作目录");
        const QString pending = dir.path() + "/pending";
        QVERIFY(QDir().mkpath(first)); QVERIFY(QDir().mkpath(second)); QVERIFY(QDir().mkpath(pending));
        MainWindow window;
        QVERIFY(window.setLanguage("en"));
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(first);
        window.show();
        auto *pathEdit = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *browse = window.findChild<QPushButton *>("browseWorkspaceButton");
        QVERIFY2(browse, "Workspace root needs a Browse directory button");
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::create(plan->document, first));
        const QString original = first + "/generated-project/src/custom.cpp";
        QVERIFY(writeFile(original, "original"));
        window.findChild<QAction *>("workspaceEditorAction")->trigger();
        auto *browser = window.findChild<WorkspaceBrowserWidget *>();
        QVERIFY(browser); QCOMPARE(browser->workspacePath(), first);
        browser->openFile("src/custom.cpp");
        auto *preview = browser->findChild<QPlainTextEdit *>("workspacePreview");
        QVERIFY(preview); QVERIFY(!preview->isReadOnly());
        if (dirty) { preview->moveCursor(QTextCursor::End); QTest::keyClicks(preview, " changed"); }
        if (saveFailure) { QVERIFY(QFile::remove(original)); QVERIFY(QDir().mkpath(original)); }
        pathEdit->setFocus();
        QApplication::processEvents();
        if (pendingPath) pathEdit->setText(pending);
        const QString inputBeforeDialog = pathEdit->text();
        int pickerCount = 0;
        int promptCount = 0;
        QString pickerTitle;
        QFileDialog::FileMode pickerMode = QFileDialog::AnyFile;
        QString workspaceWhilePicking;
        QTimer dialogs;
        dialogs.setInterval(5);
        connect(&dialogs, &QTimer::timeout, &window, [&] {
            if (auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
                ++pickerCount;
                pickerTitle = picker->windowTitle(); pickerMode = picker->fileMode();
                workspaceWhilePicking = browser->workspacePath();
                if (acceptPicker) {
                    picker->setDirectory(second); picker->selectFile(second);
                    QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                } else picker->reject();
            } else if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++promptCount;
                for (auto *button : box->buttons()) {
                    if (box->buttonRole(button) == decision) { button->click(); return; }
                }
                box->reject();
            }
        });
        dialogs.start();
        QTest::mouseClick(browse, Qt::LeftButton);
        dialogs.stop();
        QApplication::processEvents();
        QCOMPARE(pickerCount, 1);
        QCOMPARE(pickerTitle, QString("Select workspace directory"));
        QCOMPARE(pickerMode, QFileDialog::Directory);
        QCOMPARE(workspaceWhilePicking, first);
        QCOMPARE(promptCount, dirty && acceptPicker ? 1 : 0);
        const bool switched = acceptPicker && (!dirty || (decision != QMessageBox::RejectRole && !saveFailure));
        QCOMPARE(pathEdit->text(), !acceptPicker ? inputBeforeDialog : switched ? second : first);
        QCOMPARE(browser->workspacePath(), switched ? second : first);
        QCOMPARE(preview->toPlainText(), switched ? QString() : dirty ? QString("original changed") : QString("original"));
        QCOMPARE(browser->hasUnsavedChanges(), dirty && !switched);
        if (saveFailure) QVERIFY(QFileInfo(original).isDir());
        else QCOMPARE(readFile(original), dirty && switched && decision == QMessageBox::AcceptRole
                          ? QByteArray("original changed") : QByteArray("original"));
        QVERIFY(QDir(second).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    }
    void scaffoldFailureReachesGuiWithoutChangingOldProject_data()
    {
        QTest::addColumn<QString>("failure");
        QTest::addColumn<QString>("reason");
        QTest::newRow("blueprint-mismatch") << "mismatch" << "Blueprint or scaffold version changed; use a new workspace";
        QTest::newRow("protected-changed") << "changed" << "Scaffold file was manually changed or removed: src/main.cpp";
        QTest::newRow("untracked-project") << "untracked" << "Refusing to overwrite an untracked project file: src/main.cpp";
    }
    void scaffoldFailureReachesGuiWithoutChangingOldProject()
    {
        QFETCH(QString, failure);
        QFETCH(QString, reason);
        QTemporaryDir dir;
        int calls = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            ++calls; return new DeferredClient(parent);
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepare(window, dir.path()));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        auto old = plan->document;
        if (failure == "mismatch") old.nodes[1].description += " old contract";
        if (failure != "untracked") QVERIFY(ProjectScaffolder::createRuntime(old, dir.path()));
        if (failure != "mismatch") QVERIFY(writeFile(dir.path() + "/generated-project/src/main.cpp", "// manual source"));
        const auto before = fileHashes(dir.path());
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        auto *status = window.findChild<QLabel *>("generationStatus");
        QCOMPARE(calls, 0);
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QCOMPARE(fileHashes(dir.path()), before);
        QVERIFY2(status->text().contains(reason), qPrintable(status->text()));
        QVERIFY(status->text().contains("Could not initialize workspace scaffold:"));
        const QString english = status->text();
        QVERIFY(window.setLanguage("zh_CN"));
        QVERIFY(status->text().contains(QString::fromUtf8("无法初始化工作区工程骨架：")));
        QVERIFY(status->text().contains(reason));
        QVERIFY(window.setLanguage("en"));
        QCOMPARE(status->text(), english);
        QTemporaryDir empty;
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(empty.path());
        generate->trigger();
        QCOMPARE(calls, 1);
        QVERIFY(status->text().contains("Generating"));
        QVERIFY(!status->text().contains(reason));
        window.findChild<QAction *>("cancelGenerationAction")->trigger();
        QCOMPARE(fileHashes(dir.path()), before);
    }
    void synchronousCompletionUsesCapturedBlueprint()
    {
        QTemporaryDir dir;
        MainWindow window([](const AiProviderSettings &, QObject *parent) {
            return new SynchronousClient(parent);
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        QVERIFY(!generate->isEnabled());
        dialog->findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(readFile(dir.path()+"/generated-project/src/modules/compute/implementation/worker.cpp"), QByteArray("// candidate"));
        QVERIFY(readFile(dir.path()+"/generation-manifest.json").contains("accepted"));
        dialog->close();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        const auto accepted = fileHashes(dir.path());

        // Editing a completed blueprint retires the old result, even if the edit is undone.
        QVERIFY(EditorFixture::removeEdge(window));
        window.undoV2();
        QTRY_VERIFY_WITH_TIMEOUT(window.isV2GenerationAvailable(), 30000);
        QVERIFY(EditorFixture::selectNode(window, 1));
        QVERIFY(generate->isEnabled());
        auto *controller = window.findChild<GenerationController *>("generationController");
        QVERIFY(controller);
        QCOMPARE(controller->state(), GenerationController::State::Idle);
        QCOMPARE(controller->phase(), GenerationController::Phase::Idle);
        auto *status = window.findChild<QLabel *>("generationStatus");
        QVERIFY(status);
        const QString expectedStatus = qEnvironmentVariableIsEmpty("BLUEPRINT_AI_API_KEY")
            ? QStringLiteral("AI not configured")
            : QStringLiteral("1/2 modules accepted");
        QCOMPARE(status->text(), expectedStatus);
        QVERIFY(status->toolTip().contains(QStringLiteral("1/2 modules accepted")));
        QVERIFY(!window.findChild<QLabel *>("buildProjectSummary")->text().contains("Cancelled"));
        QCOMPARE(fileHashes(dir.path()), accepted);
    }
    void runtimeGenerationRejectsLegacyWorkspaceWithoutWriting()
    {
        QTemporaryDir dir; int calls = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) { ++calls; return new DeferredClient(parent); });
        QVERIFY(window.setLanguage("en")); QVERIFY(prepare(window, dir.path()));
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan.has_value());
        QVERIFY(ProjectScaffolder::create(plan->document, dir.path()));
        const auto before = fileHashes(dir.path());
        window.findChild<QAction *>("generateSelectedNodeAction")->trigger();
        QCOMPARE(calls, 0); QCOMPARE(fileHashes(dir.path()), before);
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(window.findChild<QLabel *>("generationStatus")->text().contains("new workspace"));
    }
    void staleResponseCannotReplaceNewRequest()
    {
        QTemporaryDir dir;
        DeferredClient *client = nullptr;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            client = new DeferredClient(parent); return client;
        });
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        auto *status = window.findChild<QLabel *>("generationStatus");
        generate->trigger();
        QPointer<DeferredClient> old = client;
        const QUuid oldId = client->request.requestId;
        window.findChild<QAction *>("cancelGenerationAction")->trigger();
        generate->trigger();
        QVERIFY(client != old.data());
        if (old) emit old->responseReady(oldId, response());
        emit client->responseReady(oldId, response());
        QVERIFY(status->text().contains("Generating"));
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        emit client->responseReady(client->request.requestId, response());
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("rejectCandidateButton")->click();
        QVERIFY(readFile(dir.path()+"/generation-manifest.json").contains("rejected"));
        QVERIFY(!QFileInfo::exists(dir.path()+"/generated-project/src/modules/compute/implementation/worker.cpp"));
    }
    void unsafeResponseFailsWithoutReview()
    {
        QTemporaryDir dir;
        MainWindow window([](const AiProviderSettings &, QObject *parent) {
            auto *fake = new FakeAiClient(parent);
            fake->setSuccessfulResponse("invalid response");
            return fake;
        });
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        QTRY_VERIFY(window.findChild<QLabel *>("generationStatus")->text().contains("Failed"));
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(generate->isEnabled());
        QVERIFY(!readFile(dir.path()+"/generation-manifest.json").contains("pending"));
    }
    void toolbarReconfirmsChangedModelBeforeSending()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QSettings().setValue("ai/model", "model-A");
        int clients = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            ++clients;
            return new DeferredClient(parent);
        });
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        auto *action = window.findChild<QAction *>("generateSelectedNodeAction");
        auto *toolbar = window.findChild<QToolBar *>("blueprintToolbar");
        QVERIFY(action && toolbar && action->isEnabled());
        auto *button = qobject_cast<QAbstractButton *>(toolbar->widgetForAction(action));
        QVERIFY(button && button->isEnabled());
        QVERIFY(action->toolTip().contains("model-A"));
        const auto before = fileHashes(workspace.path());

        // Another window saves a new model while this toolbar still advertises the old one.
        QSettings otherWindow;
        otherWindow.setValue("ai/model", "model-B");
        otherWindow.sync();
        QCOMPARE(otherWindow.status(), QSettings::NoError);
        QVERIFY(action->toolTip().contains("model-A"));
        QVERIFY(usePlanDialog(window, [&](QDialog *dialog, QListWidget *nodes, QPushButton *start) {
            auto *provider = dialog->findChild<QLabel *>("generationPlanProvider");
            QVERIFY(provider && provider->text().contains("model-B"));
            QVERIFY(!provider->text().contains("model-A"));
            auto *compute = planItem(nodes, "compute");
            auto *result = planItem(nodes, "result");
            QVERIFY(compute && result);
            QCOMPARE(compute->checkState(), Qt::Checked);
            QCOMPARE(result->checkState(), Qt::Unchecked);
            QCOMPARE(nodes->currentItem(), compute);
            QVERIFY(start->isEnabled() && !start->isDefault());
            QCOMPARE(clients, 0);
            dialog->reject();
        }, button));
        QCoreApplication::processEvents();
        QCOMPARE(clients, 0);
        auto *controller = window.findChild<GenerationController *>("generationController");
        QVERIFY(controller && !controller->wasRequestDispatched());
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QCOMPARE(fileHashes(workspace.path()), before);
    }
    void planPreviewsOnlyTheSelectedRequestBeforeSending()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QSettings().setValue("ai/model", "scope-test");
        int clients = 0;
        DeferredClient *client = nullptr;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            ++clients;
            return client = new DeferredClient(parent);
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        const auto before = fileHashes(workspace.path());
        QString preview;
        QVERIFY(usePlanDialog(window, [&](QDialog *dialog, QListWidget *nodes, QPushButton *start) {
            auto *provider = dialog->findChild<QLabel *>("generationPlanProvider");
            auto *scope = dialog->findChild<QLabel *>("generationPlanScope");
            QVERIFY(provider && scope);
            QVERIFY(provider->text().contains("scope-test"));
            QVERIFY(provider->text().contains(AiProviderSettings::load(QSettings()).displayOrigin()));
            QCOMPARE(scope->text(), P2GContext::generationScope());
            QVERIFY(scope->text().contains("stay local"));
            QVERIFY(!start->isDefault());
            auto *compute = planItem(nodes, "compute");
            auto *result = planItem(nodes, "result");
            QVERIFY(compute && result);
            nodes->setCurrentItem(compute);
            preview = previewContext(dialog);
            QVERIFY(preview.contains("Produce the runtime values"));
            QVERIFY(!preview.contains("Display the runtime values"));
            nodes->setCurrentItem(result);
            const auto other = previewContext(dialog);
            QVERIFY(other.contains("Display the runtime values"));
            QVERIFY(!other.contains("Produce the runtime values"));
            result->setCheckState(Qt::Unchecked);
            QVERIFY(!previewContext(dialog).contains("Display the runtime values"));
            compute->setCheckState(Qt::Unchecked);
            QVERIFY(!start->isEnabled());
            QCOMPARE(clients, 0);
            dialog->reject();
        }));
        QCOMPARE(clients, 0);
        QCOMPARE(fileHashes(workspace.path()), before);

        QVERIFY(usePlanDialog(window, [&](QDialog *dialog, QListWidget *, QPushButton *start) {
            auto *plan = qobject_cast<GenerationPlanDialog *>(dialog);
            QVERIFY(plan);
            plan->selectOnly("compute");
            QCOMPARE(previewContext(dialog), preview);
            QCOMPARE(clients, 0);
            start->click();
        }));
        QCOMPARE(clients, 1);
        QVERIFY(client);
        const auto prompt = client->request.prompt;
        for (const auto &text : {preview, prompt}) {
            QVERIFY(text.contains("P2B Qt Runtime"));
            QVERIFY(text.contains("Produce the runtime values"));
            QVERIFY(text.contains("result")); // adjacent public interface
            QVERIFY(!text.contains("Display the runtime values"));
            QVERIFY(text.contains("modules/compute/contract.h"));
            QVERIFY(text.contains("contracts/types.h"));
            QVERIFY(!text.contains("modules/result/contract.h"));
            QVERIFY(!text.contains(workspace.path()));
        }
        emit client->responseReady(client->request.requestId, response());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        QVERIFY(acceptAndCloseReview(window));
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(usePlanDialog(window, [&](QDialog *dialog, QListWidget *, QPushButton *) {
            auto *plan = qobject_cast<GenerationPlanDialog *>(dialog);
            QVERIFY(plan);
            plan->selectOnly("compute");
            const auto replacement = previewContext(dialog);
            QVERIFY(replacement.contains("src/modules/compute/implementation/worker.cpp"));
            QVERIFY(!replacement.contains("// candidate"));
            dialog->reject();
        }));
        QCOMPARE(clients, 1);
    }

    void progressDockTracksPlanAndStopsFollowing()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QList<PlannedClient *> clients;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        QVERIFY(usePlanDialog(window, [](QDialog *, QListWidget *nodes, QPushButton *start) {
            auto *compute = planItem(nodes, "compute");
            auto *result = planItem(nodes, "result");
            QVERIFY(compute && result);
            QVERIFY(compute->flags().testFlag(Qt::ItemIsUserCheckable));
            compute->setCheckState(Qt::Checked);
            result->setCheckState(Qt::Checked);
            QVERIFY(start->isEnabled());
            start->click();
        }));
        QTRY_COMPARE(clients.size(), 1);
        QCOMPARE(clients.first()->requestedNodes, QStringList{"compute"});
        QTRY_VERIFY(!clients.first()->pending.isEmpty());
        QVERIFY(clients.first()->replyNext());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        auto *progress = window.findChild<GenerationProgressWidget *>();
        auto *dock = window.findChild<QDockWidget *>("generationProgressDock");
        QVERIFY(progress && dock && dock->isVisible());
        QCOMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                 GenerationProgressWidget::tr("Awaiting review"));
        QCOMPARE(progress->findChild<QLabel *>("generationProgressCountLabel")->text(),
                 GenerationProgressWidget::tr("Completed 0/2"));
        QCOMPARE(progress->findChild<QLabel *>("generationProgressPendingLabel")->text(),
                 GenerationProgressWidget::tr("Pending review: 1"));
        const QString context = progressText(window, "generationProgressContextLabel");
        QVERIFY(context.contains("compute"));
        QVERIFY(!progressText(window, "generationProgressElapsedLabel").isEmpty());
        QVERIFY(progressShown(window, "generationProgressStopFollowingButton"));
        QVERIFY(!progressShown(window, "generationProgressCancelButton"));

        // Stop following in the review branch keeps only the current module.
        progress->findChild<QPushButton *>("generationProgressStopFollowingButton")->click();
        QVERIFY(window.findChild<CandidateReviewDialog *>());
        QCOMPARE(progressText(window, "generationProgressDetailLabel"),
                 MainWindow::tr("Further generation stopped. Accepted files were kept."));
        QVERIFY(acceptAndCloseReview(window));
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Completed"));
        QCOMPARE(progress->findChild<QLabel *>("generationProgressCountLabel")->text(),
                 GenerationProgressWidget::tr("Completed 1/1"));
        QCOMPARE(clients.first()->requestedNodes, QStringList{"compute"});
        QVERIFY(!progressShown(window, "generationProgressRetryButton"));
        QVERIFY(!progressShown(window, "generationProgressStopFollowingButton"));
    }

    void cancelShowsChargeNoticeAndRetryUsesConfirmedPlan()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QList<PlannedClient *> clients;
        QStringList seenModels;
        MainWindow window([&](const AiProviderSettings &provider, QObject *parent) {
            seenModels.append(provider.model);
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        QVERIFY(generate && generate->isEnabled());
        generate->trigger();
        QCOMPARE(clients.size(), 1);
        auto *progress = window.findChild<GenerationProgressWidget *>();
        QVERIFY(progress);
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Waiting for model"));
        QVERIFY(progressShown(window, "generationProgressCancelButton"));
        auto *billing = progress->findChild<QLabel *>("generationProgressBillingNotice");
        QVERIFY(billing && !billing->isHidden());
        QVERIFY(billing->text().contains("charges"));
        progress->findChild<QPushButton *>("generationProgressCancelButton")->click();
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Cancelled"));
        QVERIFY(billing && !billing->isHidden());
        QVERIFY(billing->text().contains("charges"));
        QCOMPARE(progressText(window, "generationProgressDetailLabel"), QStringLiteral("Generation cancelled."));
        QVERIFY(progressShown(window, "generationProgressRetryButton"));
        // A late reply after cancel must be ignored.
        const int before = clients.size();
        QVERIFY(clients.first()->replyNext());
        QCoreApplication::processEvents();
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QCOMPARE(clients.size(), before);

        // Changing the provider is honoured by the explicit retry plan confirmation.
        QSettings().setValue("ai/model", QStringLiteral("different-model"));
        bool dialogSeen = false;
        QStringList listedNodes;
        auto *retry = progress->findChild<QPushButton *>("generationProgressRetryButton");
        QVERIFY(retry && retry->isEnabled());
        QObject lifetime;
        bool mentionedModel = false;
        QString retryPreview;
        QTimer::singleShot(0, &lifetime, [&] {
            QPointer<QDialog> dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) dialog = window.findChild<QDialog *>("generationPlanDialog");
            if (!dialog) return;
            auto *nodes = dialog->findChild<QListWidget *>("generationPlanNodes");
            auto *start = dialog->findChild<QPushButton *>("startGenerationPlan");
            const auto labels = dialog->findChildren<QLabel *>();
            if (dialog->objectName() != "generationPlanDialog" || !nodes || !start) {
                if (dialog && dialog->isVisible()) dialog->reject();
                return;
            }
            dialogSeen = true;
            for (int i = 0; i < nodes->count(); ++i)
                listedNodes.append(nodes->item(i)->data(Qt::UserRole).toString());
            for (auto *label : labels)
                if (label->text().contains("different-model")) mentionedModel = true;
            retryPreview = previewContext(dialog);
            start->click();
        });
        retry->click();
        QVERIFY(dialogSeen);
        QVERIFY(mentionedModel);
        QCOMPARE(listedNodes, QStringList{"compute"});
        QVERIFY(retryPreview.contains("modules/compute/contract.h"));
        QVERIFY(retryPreview.contains("result"));
        QVERIFY(!retryPreview.contains("Display the runtime values"));
        QTRY_VERIFY(clients.size() == 2);
        QCOMPARE(clients.last()->requestedNodes, QStringList{"compute"});
        QCOMPARE(seenModels.constLast(), QStringLiteral("different-model"));
        QVERIFY(clients.last()->replyNext());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        QVERIFY(acceptAndCloseReview(window));
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Completed"));
        QCOMPARE(progress->findChild<QLabel *>("generationProgressCountLabel")->text(),
                 GenerationProgressWidget::tr("Completed 1/1"));
    }

    void retryTargetsSecondPlannedModule_data()
    {
        QTest::addColumn<bool>("beforeDispatch");
        QTest::newRow("model-changed-between-modules") << true;
        QTest::newRow("second-request-failed") << false;
    }

    void retryTargetsSecondPlannedModule()
    {
        QFETCH(bool, beforeDispatch);
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QSettings().setValue("ai/model", "first-model");
        QList<PlannedClient *> clients;
        QStringList models;
        MainWindow window([&](const AiProviderSettings &settings, QObject *parent) {
            models.append(settings.model);
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        QVERIFY(usePlanDialog(window, [](QDialog *, QListWidget *nodes, QPushButton *start) {
            QCOMPARE(nodes->count(), 2);
            start->click();
        }));
        QTRY_COMPARE(clients.size(), 1);
        QVERIFY(clients.first()->replyNext());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        QVERIFY(acceptAndCloseReview(window));
        auto *progress = window.findChild<GenerationProgressWidget *>();
        QVERIFY(progress);
        if (beforeDispatch) {
            // The next module is started by a queued call after the first review.
            QSettings().setValue("ai/model", "new-model");
            QTRY_COMPARE(progress->state().phase, GenerationController::Phase::Cancelled);
            QCOMPARE(clients.size(), 1);
            QVERIFY(!progress->state().requestDispatched);
            QVERIFY(progressText(window, "generationProgressSteps").isEmpty());
        } else {
            QTRY_COMPARE(clients.size(), 2);
            QCOMPARE(clients.last()->requestedNodes, QStringList{"result"});
            QVERIFY(!clients.last()->pending.isEmpty());
            const auto id = clients.last()->pending.first().id;
            emit clients.last()->requestFailed(id, {AiErrorKind::Timeout, 504, "provider detail"});
            QTRY_COMPARE(progress->state().phase, GenerationController::Phase::Failed);
            QVERIFY(progress->state().requestDispatched);
            QSettings().setValue("ai/model", "new-model");
        }
        QVERIFY(EditorFixture::selectNode(window, 2));
        QVERIFY(EditorFixture::selectNode(window, 1)); // canvas now points at compute
        QCOMPARE(progress->state().nodeId, QStringLiteral("result"));
        QCOMPARE(progress->state().completedCount, 1);
        auto *retry = progress->findChild<QPushButton *>("generationProgressRetryButton");
        QVERIFY(retry && retry->toolTip().contains("result"));
        const int requests = clients.size();
        QVERIFY(usePlanDialog(window, [&](QDialog *dialog, QListWidget *nodes, QPushButton *start) {
            QCOMPARE(nodes->count(), 1);
            QVERIFY(planItem(nodes, "result"));
            auto *destination = dialog->findChild<QLabel *>("generationPlanProvider");
            QVERIFY(destination && destination->text().contains("new-model"));
            const auto context = previewContext(dialog);
            QVERIFY(context.contains("modules/result/contract.h"));
            QVERIFY(context.contains("compute"));
            QVERIFY(!context.contains("Produce the runtime values"));
            QCOMPARE(clients.size(), requests);
            QVERIFY(start->isEnabled());
            start->click();
        }, retry));
        QTRY_COMPARE(clients.size(), requests + 1);
        QCOMPARE(models.last(), QStringLiteral("new-model"));
        QCOMPARE(clients.last()->requestedNodes, QStringList{"result"});
        QCOMPARE(progress->state().modelName, QStringLiteral("new-model"));
        QCOMPARE(progress->state().completedCount, 1);
        QCOMPARE(progress->state().totalCount, 2);
        QVERIFY(clients.last()->replyNext());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        QVERIFY(acceptAndCloseReview(window));
        QTRY_COMPARE(progress->state().phase, GenerationController::Phase::Completed);
        QCOMPARE(progress->state().completedCount, 2);
    }

    void retryFollowsResumedReviewAfterCancellingAnotherModule()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QList<PlannedClient *> clients;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        });
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        auto *progress = window.findChild<GenerationProgressWidget *>();
        QVERIFY(progress);

        // Leave compute pending, then cancel a separate request for result.
        window.findChild<QAction *>("generateSelectedNodeAction")->trigger();
        QCOMPARE(clients.size(), 1);
        QVERIFY(clients.last()->replyNext());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        window.findChild<CandidateReviewDialog *>()->close();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QVERIFY(usePlanDialog(window, [](QDialog *, QListWidget *nodes, QPushButton *start) {
            auto *result = planItem(nodes, "result");
            QVERIFY(result && result->checkState() == Qt::Checked);
            start->click();
        }));
        QTRY_COMPARE(clients.size(), 2);
        QCOMPARE(clients.last()->requestedNodes, QStringList{"result"});
        progress->findChild<QPushButton *>("generationProgressCancelButton")->click();
        QTRY_VERIFY(progressShown(window, "generationProgressResumeReviewButton"));
        progress->findChild<QPushButton *>("generationProgressResumeReviewButton")->click();
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        auto *review = window.findChild<CandidateReviewDialog *>();
        review->findChild<QPushButton *>("rejectCandidateButton")->click();
        review->close();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QCOMPARE(progress->state().nodeId, QString("compute"));
        QCOMPARE(progress->state().phase, GenerationController::Phase::Rejected);
        QVERIFY(progressShown(window, "generationProgressRetryButton"));
        QCOMPARE(clients.size(), 2);

        // Rejected modules need explicit selection. Only the resumed module may be retried.
        QStringList listed;
        bool requiresSelection = false;
        QObject lifetime;
        QTimer::singleShot(0, &lifetime, [&] {
            auto *plan = window.findChild<QDialog *>("generationPlanDialog");
            if (!plan) return;
            auto *nodes = plan->findChild<QListWidget *>("generationPlanNodes");
            auto *start = plan->findChild<QPushButton *>("startGenerationPlan");
            for (int i = 0; i < nodes->count(); ++i)
                listed.append(nodes->item(i)->data(Qt::UserRole).toString());
            if (auto *compute = planItem(nodes, "compute")) {
                requiresSelection = !start->isEnabled() && compute->checkState() == Qt::Unchecked;
                compute->setCheckState(Qt::Checked);
            }
            if (start->isEnabled()) start->click();
            else plan->reject();
        });
        progress->findChild<QPushButton *>("generationProgressRetryButton")->click();
        QCOMPARE(listed, QStringList{"compute"});
        QVERIFY(requiresSelection);
        QCOMPARE(clients.size(), 3);
        QCOMPARE(clients.last()->requestedNodes, QStringList{"compute"});

        // result never received a candidate. A failed resume must not offer the old compute retry.
        progress->findChild<QPushButton *>("generationProgressCancelButton")->click();
        QVERIFY(progressShown(window, "generationProgressRetryButton"));
        QVERIFY(EditorFixture::selectNode(window, 2));
        auto *resume = window.findChild<QAction *>("resumeReviewAction");
        QVERIFY(resume && resume->isEnabled());
        resume->trigger();
        QCOMPARE(progress->state().phase, GenerationController::Phase::Failed);
        QCOMPARE(progress->state().nodeId, QString("result"));
        QCOMPARE(progress->state().completedCount, 0);
        QCOMPARE(progress->state().totalCount, 1);
        QVERIFY(!progress->state().requestDispatched && !progress->state().fromCache);
        QVERIFY(!progressShown(window, "generationProgressRetryButton"));
        QCOMPARE(clients.size(), 3);
    }

    void pendingReviewIsReusedWithoutProviderRequest()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QList<PlannedClient *> clients;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        });
        QVERIFY(window.setLanguage("en"));
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        QCOMPARE(clients.size(), 1);
        QVERIFY(clients.first()->replyNext());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        // Close without resolving: the persisted review record stays pending.
        window.findChild<CandidateReviewDialog *>()->close();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        auto *progress = window.findChild<GenerationProgressWidget *>();
        QVERIFY(progress);
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Awaiting review"));
        QVERIFY(progressShown(window, "generationProgressResumeReviewButton"));
        QCOMPARE(progressText(window, "generationProgressPendingLabel"),
                 GenerationProgressWidget::tr("Pending review: 1"));

        // Generating again reuses the existing review record: no provider request.
        QSettings().setValue("ai/model", "new-review-model");
        QVERIFY(generate->isEnabled());
        generate->trigger();
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        QCOMPARE(clients.size(), 1);
        QCOMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                 GenerationProgressWidget::tr("Awaiting review"));
        QVERIFY(progressText(window, "generationProgressWaitHint").contains("Reused existing review record"));
        QVERIFY(progressText(window, "generationProgressWaitHint").contains("no provider request"));
        QVERIFY(progressText(window, "generationProgressContextLabel").contains("Cached"));
        QVERIFY(progressShown(window, "generationProgressResumeReviewButton") == false);
        QVERIFY(progressText(window, "generationProgressDetailLabel").contains("Reused existing review record"));
        auto *billing = progress->findChild<QLabel *>("generationProgressBillingNotice");
        QVERIFY(!billing || billing->isHidden());

        // This cache hit did not display a plan. Regenerating still requires consent.
        auto *review = window.findChild<CandidateReviewDialog *>();
        auto *confirm = review->findChild<QCheckBox *>("reviewProviderConfirmation");
        auto *summary = review->findChild<QLabel *>("reviewProviderSummary");
        auto *submit = review->findChild<QPushButton *>("submitReviewButton");
        QVERIFY(confirm && summary && submit);
        review->findChild<QPlainTextEdit *>("commentTextEdit")->setPlainText("Explain the output.");
        review->findChild<QPushButton *>("addCommentButton")->click();
        QVERIFY(summary->text().contains("new-review-model"));
        QVERIFY(confirm->isVisible() && !confirm->isChecked() && !submit->isEnabled());
        submit->click();
        QCOMPARE(clients.size(), 1);
        confirm->click();
        QVERIFY(submit->isEnabled());
        review->close();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());

        // Tampering with the candidate breaks reuse and keeps the original validation.
        QDirIterator candidates(QDir(workspace.path()).filePath("candidates"),
                                QDir::Files, QDirIterator::Subdirectories);
        QString candidateFile;
        while (candidates.hasNext()) {
            const QString path = candidates.next();
            if (path.contains("/implementation/")) {
                candidateFile = path;
                break;
            }
        }
        QVERIFY(!candidateFile.isEmpty());
        QVERIFY(writeFile(candidateFile, "// tampered"));
        generate->trigger();
        QCoreApplication::processEvents();
        QVERIFY(!window.findChild<CandidateReviewDialog *>());
        QCOMPARE(clients.size(), 1);
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Failed"));
        QVERIFY(progressText(window, "generationProgressDetailLabel").contains("incomplete"));
        QVERIFY(!progress->state().fromCache && !progress->state().requestDispatched);
        QVERIFY(progressText(window, "generationProgressWaitHint").isEmpty());
        QVERIFY(!progress->state().canRetry);
    }

    void failedPreflightDropsPreviouslyCancelledRequest()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QList<PlannedClient *> clients;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        });
        QVERIFY(prepareIn(window, project.path(), workspace.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        auto *progress = window.findChild<GenerationProgressWidget *>();
        QVERIFY(generate && progress);
        generate->trigger();
        QCOMPARE(clients.size(), 1);
        QVERIFY(clients.last()->replyNext());
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        const auto batch = window.findChild<GenerationController *>()->candidateBatch();
        QVERIFY(batch && !batch->result.files.isEmpty());
        window.findChild<CandidateReviewDialog *>()->close();
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());

        // A later cancellation for result must not remain the retry target for compute.
        QVERIFY(EditorFixture::selectNode(window, 2));
        generate->trigger();
        QCOMPARE(clients.size(), 2);
        QCOMPARE(clients.last()->requestedNodes, QStringList{"result"});
        progress->findChild<QPushButton *>("generationProgressCancelButton")->click();
        QVERIFY(progress->state().canRetry && progress->state().requestDispatched);
        QVERIFY(EditorFixture::selectNode(window, 1));
        QVERIFY(writeFile(batch->result.files.first().absoluteCandidatePath, "// tampered"));
        generate->trigger();
        QCOMPARE(progress->state().phase, GenerationController::Phase::Failed);
        QCOMPARE(progress->state().nodeId, QString("compute"));
        QVERIFY(!progress->state().canRetry && !progress->state().requestDispatched);
        QVERIFY(!progress->state().fromCache);
        QCOMPARE(clients.size(), 2);

        // Provider validation is local, even after a previously dispatched request.
        QVERIFY(EditorFixture::selectNode(window, 2));
        QSettings().setValue("ai/providerId", "invalid");
        generate->trigger();
        QCOMPARE(progress->state().phase, GenerationController::Phase::Failed);
        QCOMPARE(progress->state().nodeId, QString("result"));
        QVERIFY(!progress->state().canRetry && !progress->state().requestDispatched);
        QVERIFY(!progress->state().fromCache);
        QCOMPARE(clients.size(), 2);
    }

    void pendingReviewIsRecoveredAfterRestart()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        {
            QList<PlannedClient *> clients;
            MainWindow window([&](const AiProviderSettings &, QObject *parent) {
                auto *client = new PlannedClient(parent);
                clients.append(client);
                return client;
            });
            QVERIFY(prepareIn(window, project.path(), workspace.path()));
            window.findChild<QAction *>("generateSelectedNodeAction")->trigger();
            QCOMPARE(clients.size(), 1);
            QVERIFY(clients.first()->replyNext());
            QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
            window.findChild<CandidateReviewDialog *>()->close();
            QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        }
        int providerCalls = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            ++providerCalls;
            return new PlannedClient(parent);
        });
        QVERIFY(window.setLanguage("en"));
        window.show();
        QVERIFY(EditorFixture::open(window, project.path()));
        window.findChild<QLineEdit *>("workspacePathEdit")->setText(workspace.path());
        QVERIFY(EditorFixture::selectNode(window, 1));
        QCoreApplication::processEvents();
        auto *progress = window.findChild<GenerationProgressWidget *>();
        auto *dock = window.findChild<QDockWidget *>("generationProgressDock");
        QVERIFY(progress && dock);
        QTRY_VERIFY(dock->isVisible());
        QCOMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                 GenerationProgressWidget::tr("Awaiting review"));
        QCOMPARE(progressText(window, "generationProgressPendingLabel"),
                 GenerationProgressWidget::tr("Pending review: 1"));
        QVERIFY(progressShown(window, "generationProgressResumeReviewButton"));
        QCOMPARE(providerCalls, 0);

        progress->findChild<QPushButton *>("generationProgressResumeReviewButton")->click();
        QTRY_VERIFY(window.findChild<CandidateReviewDialog *>());
        QCOMPARE(providerCalls, 0);
        QVERIFY(acceptAndCloseReview(window));
        QTRY_VERIFY(!window.findChild<CandidateReviewDialog *>());
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Completed"));
        QCOMPARE(progress->findChild<QLabel *>("generationProgressCountLabel")->text(),
                 GenerationProgressWidget::tr("Completed 1/1"));
        QCOMPARE(providerCalls, 0);
    }

    void selectionAndDirtyStateLimitGeneration()
    {
        QTemporaryDir dir;
        int calls = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *parent) {
            ++calls;
            return new DeferredClient(parent);
        });
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        QVERIFY(generate && generate->isEnabled());
        for (int index : {0, 3, 1, 2}) {
            QVERIFY(EditorFixture::selectNode(window, index));
            QCOMPARE(generate->isEnabled(), index == 1 || index == 2);
        }
        window.v2View()->selectAllNodes();
        QVERIFY(!generate->isEnabled());
        QVERIFY(EditorFixture::selectNode(window, 1));
        QVERIFY(EditorFixture::removeEdge(window));
        QVERIFY(!generate->isEnabled());
        generate->trigger();
        QCOMPARE(calls, 0);
        QVERIFY(fileHashes(dir.path()).isEmpty());
    }

    void incrementalReusePreservesOwnershipProgressRetryAndUserFiles()
    {
        QTemporaryDir project, workspace, copyProject;
        QVERIFY(project.isValid() && workspace.isValid() && copyProject.isValid());
        QList<PlannedClient *> clients;
        QStringList seenModels;
        const auto factory = [&](const AiProviderSettings &provider, QObject *parent) {
            seenModels.append(provider.model);
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        };

        // 1. Generate and accept both modules in the project's custom workspace.
        {
            MainWindow initial(factory);
            QVERIFY(initial.setLanguage("en"));
            QVERIFY(prepareIn(initial, project.path(), workspace.path()));
            QVERIFY(usePlanDialog(initial, [](QDialog *, QListWidget *nodes, QPushButton *start) {
                auto *compute = planItem(nodes, "compute");
                auto *result = planItem(nodes, "result");
                QVERIFY(compute && result);
                compute->setCheckState(Qt::Checked);
                result->setCheckState(Qt::Checked);
                QVERIFY(start->isEnabled());
                start->click();
            }));
            QTRY_COMPARE(clients.size(), 1);
            QVERIFY(clients.last()->replyNext());
            QTRY_VERIFY(initial.findChild<CandidateReviewDialog *>());
            QVERIFY(acceptAndCloseReview(initial));
            QTRY_COMPARE(clients.size(), 2);
            QVERIFY(clients.last()->replyNext());
            QTRY_VERIFY(initial.findChild<CandidateReviewDialog *>());
            QVERIFY(acceptAndCloseReview(initial));
            QTRY_VERIFY(!initial.findChild<CandidateReviewDialog *>());
            QCOMPARE(clients.size(), 2);
        }

        const QString resultFile = workspace.filePath("generated-project/src/modules/result/implementation/worker.cpp");
        const QByteArray localEdit = readFile(resultFile) + "\n// user local extension\n";
        QVERIFY(writeFile(resultFile, localEdit));
        const QString helperFile = workspace.filePath("generated-project/src/modules/result/implementation/helper.cpp");
        const QByteArray helperBytes = "// handwritten user helper\n";
        QVERIFY(writeFile(helperFile, helperBytes));
        const QString manifestPath = workspace.filePath("generation-manifest.json");
        const QByteArray v1Manifest = readFile(manifestPath);
        QVERIFY(!v1Manifest.isEmpty());

        // 2. Make a semantic edit in the SAME project directory and reopen.
        const QString sourcePath = project.filePath("blueprint.json");
        QByteArray edited = readFile(sourcePath);
        QVERIFY(edited.contains("Produce the runtime values"));
        edited.replace("Produce the runtime values", "Produce the runtime values every second");
        QVERIFY(writeFile(sourcePath, edited));

        MainWindow revised(factory);
        QVERIFY(revised.setLanguage("en"));
        revised.show();
        QVERIFY(EditorFixture::open(revised, project.path()));
        // Same project must automatically restore its remembered workspace across semantic edits.
        QCOMPARE(revised.findChild<QLineEdit *>("workspacePathEdit")->text(), workspace.path());
        QVERIFY(revised.findChild<QLabel *>("generationStatus")->text().contains("incremental update"));
        QVERIFY(revised.findChild<QLabel *>("workflowNextStep")->text().contains("Generation plan"));

        // 3. Direct node generation routes to Generation plan, then cancel & retry via progress dock.
        QVERIFY(EditorFixture::selectNode(revised, 1));
        auto *generate = revised.findChild<QAction *>("generateSelectedNodeAction");
        QVERIFY(generate && generate->isEnabled());
        bool openedPlanFromDirectGenerate = false;
        {
            QObject lifetime;
            QTimer::singleShot(0, &lifetime, [&] {
                QPointer<QDialog> dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog) dialog = revised.findChild<QDialog *>("generationPlanDialog");
                if (!dialog) return;
                auto *nodes = dialog->findChild<QListWidget *>("generationPlanNodes");
                auto *start = dialog->findChild<QPushButton *>("startGenerationPlan");
                if (dialog->objectName() == "generationPlanDialog" && nodes && start) {
                    auto *compute = planItem(nodes, "compute");
                    auto *result = planItem(nodes, "result");
                    if (compute && result && compute->checkState() == Qt::Checked
                        && result->checkState() == Qt::Unchecked && start->isEnabled()) {
                        openedPlanFromDirectGenerate = true;
                        start->click();
                        return;
                    }
                }
                if (dialog && dialog->isVisible()) dialog->reject();
            });
            generate->trigger();
        }
        QVERIFY(openedPlanFromDirectGenerate);
        QTRY_COMPARE(clients.size(), 3);
        QCOMPARE(clients.last()->requestedNodes, QStringList{"compute"});
        auto *progress = revised.findChild<GenerationProgressWidget *>();
        QVERIFY(progress);
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Waiting for model"));
        QVERIFY(progressShown(revised, "generationProgressCancelButton"));
        auto *billing = progress->findChild<QLabel *>("generationProgressBillingNotice");
        QVERIFY(billing && !billing->isHidden() && billing->text().contains("charges"));

        // Cancel leaves the v1 manifest and user files completely untouched.
        progress->findChild<QPushButton *>("generationProgressCancelButton")->click();
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Cancelled"));
        QVERIFY(progressShown(revised, "generationProgressRetryButton"));
        QCOMPARE(readFile(manifestPath), v1Manifest);
        QVERIFY(!QFileInfo::exists(workspace.filePath("incremental/module-baselines.json")));
        QCOMPARE(readFile(resultFile), localEdit);
        QCOMPARE(readFile(helperFile), helperBytes);

        // Retry from progress dock must preserve incremental transition and confirm provider change.
        QSettings().setValue("ai/model", QStringLiteral("retry-incremental-model"));
        bool retryDialogSeen = false;
        QStringList retryListed;
        {
            QObject lifetime;
            QTimer::singleShot(0, &lifetime, [&] {
                QPointer<QDialog> dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog) dialog = revised.findChild<QDialog *>("generationPlanDialog");
                if (!dialog) return;
                auto *nodes = dialog->findChild<QListWidget *>("generationPlanNodes");
                auto *start = dialog->findChild<QPushButton *>("startGenerationPlan");
                if (dialog->objectName() == "generationPlanDialog" && nodes && start) {
                    retryDialogSeen = true;
                    for (int i = 0; i < nodes->count(); ++i)
                        retryListed.append(nodes->item(i)->data(Qt::UserRole).toString());
                    if (start->isEnabled()) {
                        start->click();
                        return;
                    }
                }
                if (dialog && dialog->isVisible()) dialog->reject();
            });
            progress->findChild<QPushButton *>("generationProgressRetryButton")->click();
        }
        QVERIFY(retryDialogSeen);
        QCOMPARE(retryListed, QStringList{"compute"});
        QTRY_COMPARE(clients.size(), 4);
        QCOMPARE(clients.last()->requestedNodes, QStringList{"compute"});
        QCOMPARE(seenModels.constLast(), QStringLiteral("retry-incremental-model"));
        QVERIFY(clients.last()->replyNext());
        QTRY_VERIFY(revised.findChild<CandidateReviewDialog *>());
        QVERIFY(acceptAndCloseReview(revised));
        QTRY_VERIFY(!revised.findChild<CandidateReviewDialog *>());
        QTRY_COMPARE(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text(),
                     GenerationProgressWidget::tr("Completed"));
        QCOMPARE(progress->findChild<QLabel *>("generationProgressCountLabel")->text(),
                 GenerationProgressWidget::tr("Completed 1/1"));
        QVERIFY(readFile(manifestPath) != v1Manifest);
        QVERIFY(QFileInfo::exists(workspace.filePath("incremental/module-baselines.json")));
        QCOMPARE(readFile(resultFile), localEdit);
        QCOMPARE(readFile(helperFile), helperBytes);

        // Already-accepted node sends no extra provider request.
        QVERIFY(EditorFixture::selectNode(revised, 1));
        generate->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(clients.size(), 4);

        // 4. A copied project in a different directory must never reuse or mutate this workspace.
        QVERIFY(writeFile(copyProject.filePath("blueprint.json"), edited));
        const auto protectedHashes = fileHashes(workspace.path());
        MainWindow copied(factory);
        QVERIFY(copied.setLanguage("en"));
        copied.show();
        QVERIFY(EditorFixture::open(copied, copyProject.path()));
        auto *copiedPath = copied.findChild<QLineEdit *>("workspacePathEdit");
        QVERIFY(copiedPath->text().isEmpty());
        copiedPath->setText(workspace.path());
        QVERIFY(EditorFixture::selectNode(copied, 1));
        copied.findChild<QAction *>("generateSelectedNodeAction")->trigger();
        QCoreApplication::processEvents();
        QVERIFY(copied.findChild<QLabel *>("generationStatus")->text().contains("different project directory"));
        QCOMPARE(clients.size(), 4);
        QCOMPARE(fileHashes(workspace.path()), protectedHashes);

        copied.findChild<QAction *>("generationPlanAction")->trigger();
        QCoreApplication::processEvents();
        QVERIFY(!copied.findChild<QDialog *>("generationPlanDialog"));
        QCOMPARE(clients.size(), 4);
        QCOMPARE(fileHashes(workspace.path()), protectedHashes);
    }

    void incrementalCarriedOverUnaffectedModuleStaysReadyToBuildAndContractsOnlyRefreshesUi()
    {
        QTemporaryDir project, workspace;
        QVERIFY(project.isValid() && workspace.isValid());
        QList<PlannedClient *> clients;
        const auto factory = [&](const AiProviderSettings &, QObject *parent) {
            auto *client = new PlannedClient(parent);
            clients.append(client);
            return client;
        };

        // Initial generation and acceptance of both modules (no local disk edits).
        {
            MainWindow initial(factory);
            QVERIFY(initial.setLanguage("en"));
            QVERIFY(prepareIn(initial, project.path(), workspace.path()));
            QVERIFY(usePlanDialog(initial, [](QDialog *, QListWidget *nodes, QPushButton *start) {
                planItem(nodes, "compute")->setCheckState(Qt::Checked);
                planItem(nodes, "result")->setCheckState(Qt::Checked);
                start->click();
            }));
            QTRY_COMPARE(clients.size(), 1);
            QVERIFY(clients.last()->replyNext());
            QTRY_VERIFY(initial.findChild<CandidateReviewDialog *>());
            QVERIFY(acceptAndCloseReview(initial));
            QTRY_COMPARE(clients.size(), 2);
            QVERIFY(clients.last()->replyNext());
            QTRY_VERIFY(initial.findChild<CandidateReviewDialog *>());
            QVERIFY(acceptAndCloseReview(initial));
            QTRY_VERIFY(!initial.findChild<CandidateReviewDialog *>());
        }

        // Semantic change affecting only compute: after updating compute, unaffected result stays Ready to build.
        const QString sourcePath = project.filePath("blueprint.json");
        QByteArray v2Source = readFile(sourcePath);
        v2Source.replace("Produce the runtime values", "Produce the runtime values on demand");
        QVERIFY(writeFile(sourcePath, v2Source));
        const QString resultFile = workspace.filePath("generated-project/src/modules/result/implementation/worker.cpp");
        const QByteArray resultBytes = readFile(resultFile);

        {
            MainWindow updated(factory);
            QVERIFY(updated.setLanguage("en"));
            updated.show();
            QVERIFY(EditorFixture::open(updated, project.path()));
            QCOMPARE(updated.findChild<QLineEdit *>("workspacePathEdit")->text(), workspace.path());
            QVERIFY(usePlanDialog(updated, [](QDialog *, QListWidget *nodes, QPushButton *start) {
                QCOMPARE(planItem(nodes, "compute")->checkState(), Qt::Checked);
                QCOMPARE(planItem(nodes, "result")->checkState(), Qt::Unchecked);
                start->click();
            }));
            QTRY_COMPARE(clients.size(), 3);
            QVERIFY(clients.last()->replyNext());
            QTRY_VERIFY(updated.findChild<CandidateReviewDialog *>());
            QVERIFY(acceptAndCloseReview(updated));
            QTRY_VERIFY(!updated.findChild<CandidateReviewDialog *>());

            QTRY_COMPARE(updated.findChild<QLabel *>("generationStatus")->text(), QStringLiteral("Ready to build"));
            QVERIFY(updated.findChild<QAction *>("toolbarBuildAction")->isEnabled());

            // Direct generation on the carried-over unaffected module sends no AI request.
            QVERIFY(EditorFixture::selectNode(updated, 2));
            updated.findChild<QAction *>("generateSelectedNodeAction")->trigger();
            QCoreApplication::processEvents();
            QCOMPARE(clients.size(), 3);
            QCOMPARE(readFile(resultFile), resultBytes);

            // Editing a completed blueprint must not falsely report Cancelled in the progress dock.
            QVERIFY(EditorFixture::removeEdge(updated));
            auto *progress = updated.findChild<GenerationProgressWidget *>();
            QVERIFY(progress);
            QVERIFY(progress->findChild<QLabel *>("generationProgressPhaseBadge")->text()
                    != GenerationProgressWidget::tr("Cancelled"));
        }

        // Contracts-only change (projectName punctuation only, preserving namespace):
        // updates project files locally and refreshes UI.
        QByteArray v3Source = v2Source;
        QVERIFY(v3Source.contains("\"projectName\": \"P2B Qt Runtime\""));
        v3Source.replace("\"projectName\": \"P2B Qt Runtime\"", "\"projectName\": \"P2B-Qt-Runtime\"");
        QVERIFY(writeFile(sourcePath, v3Source));
        const QString notesFile = workspace.filePath("generated-project/src/modules/compute/implementation/notes.cpp");
        QVERIFY(writeFile(notesFile, "// user note\n"));

        MainWindow contractsWindow(factory);
        QVERIFY(contractsWindow.setLanguage("en"));
        contractsWindow.show();
        QVERIFY(EditorFixture::open(contractsWindow, project.path()));
        QCOMPARE(contractsWindow.findChild<QLineEdit *>("workspacePathEdit")->text(), workspace.path());
        QVERIFY(contractsWindow.findChild<QLabel *>("generationStatus")->text().contains("project files can be updated"));
        bool clickedContractsOnly = false;
        QVERIFY(usePlanDialog(contractsWindow, [&](QDialog *dialog, QListWidget *, QPushButton *) {
            auto *contracts = dialog->findChild<QPushButton *>("updateContractsOnly");
            QVERIFY(contracts && !contracts->isHidden() && contracts->isEnabled());
            clickedContractsOnly = true;
            contracts->click();
        }));
        QVERIFY(clickedContractsOnly);
        QCOMPARE(clients.size(), 3);
        QTRY_COMPARE(contractsWindow.findChild<QLabel *>("generationStatus")->text(), QStringLiteral("Ready to build"));
        QVERIFY(readFile(workspace.filePath("generated-project/src/contracts/blueprint.json")).contains("P2B-Qt-Runtime"));
        QCOMPARE(readFile(notesFile), QByteArray("// user note\n"));
        QCOMPARE(readFile(resultFile), resultBytes);
    }
private:
    QTemporaryDir m_settings;
};
QTEST_MAIN(GenerationWorkflowTest)
#include "tst_generation_workflow.moc"
