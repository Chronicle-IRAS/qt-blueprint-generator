#include "editor_fixture.h"
#include "app/main_window.h"
#include "app/candidate_review_dialog.h"
#include "app/generation_progress_widget.h"
#include "app/workspace_browser_widget.h"
#include "ai/fake_ai_client.h"
#include "generation/project_scaffolder.h"
#include "blueprint/blueprint_validator.h"
#include <QAction>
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
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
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
bool usePlanDialog(MainWindow &window, const std::function<void(QDialog *, QListWidget *, QPushButton *)> &interact)
{
    auto *action = window.findChild<QAction *>("generationPlanAction");
    if (!action || !action->isEnabled()) return false;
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
    action->trigger();
    return handled && !QTest::currentTestFailed();
}

QListWidgetItem *planItem(QListWidget *nodes, const QString &nodeId)
{
    for (int i = 0; i < nodes->count(); ++i)
        if (nodes->item(i)->data(Qt::UserRole).toString() == nodeId) return nodes->item(i);
    return nullptr;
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
        QVERIFY(prepare(window, dir.path()));
        auto *generate = window.findChild<QAction *>("generateSelectedNodeAction");
        generate->trigger();
        auto *dialog = window.findChild<CandidateReviewDialog *>();
        QVERIFY(dialog);
        QVERIFY(!generate->isEnabled());
        dialog->findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(readFile(dir.path()+"/generated-project/src/modules/compute/implementation/worker.cpp"), QByteArray("// candidate"));
        QVERIFY(readFile(dir.path()+"/generation-manifest.json").contains("accepted"));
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
            start->click();
        });
        retry->click();
        QVERIFY(dialogSeen);
        QVERIFY(mentionedModel);
        QCOMPARE(listedNodes, QStringList{"compute"});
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
        window.findChild<CandidateReviewDialog *>()->close();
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
private:
    QTemporaryDir m_settings;
};
QTEST_MAIN(GenerationWorkflowTest)
#include "tst_generation_workflow.moc"
