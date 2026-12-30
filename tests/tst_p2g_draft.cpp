#include "app/blueprint_suggestion_dialog.h"
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_welcome_panel.h"
#include "app/main_window.h"
#include "app/project_paths.h"

#include <QAction>
#include <QComboBox>
#include <QFile>
#include <QGraphicsView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

namespace {
const QString counter = QStringLiteral("按钮计数器，初始值 8，每次加二十");

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QPushButton *button(QWidget *parent, const char *name)
{
    return parent->findChild<QPushButton *>(name);
}

struct Session
{
    QTemporaryDir parent;
    int clients = 0;
    MainWindow window{[this](const AiProviderSettings &, QObject *) -> IAiClient * {
        ++clients;
        return nullptr; // No provider may be contacted by any of these paths.
    }};
    BlueprintWelcomePanel *home = window.findChild<BlueprintWelcomePanel *>();
    QSignalSpy created{&window, &MainWindow::v2CreateFinished};
    QSignalSpy applied{&window, &MainWindow::v2PreviewFinished};
    QSignalSpy saved{&window, &MainWindow::v2SaveFinished};

    Session()
    {
        window.setV2ReaderConfiguration(V2_NODE_EXECUTABLE, V2_READER_ENTRY);
        window.setLanguage("en");
        window.resize(1060, 700);
        window.show();
    }

    template <class T> T *visible() const
    {
        for (auto *widget : window.findChildren<T *>())
            if (widget->isVisible()) return widget;
        return nullptr;
    }

    void describe(const QString &request, bool useAi = false)
    {
        home->setPrompt(request);
        home->setUseAi(useAi);
        button(home, "homePreview")->click();
    }

    QString feedback() const { return home->findChild<QLabel *>("homeFeedback")->text(); }
    QString file() const { return parent.filePath("Counter/blueprint/blueprint.json"); }

    BlueprintV2ProjectDialog *chooseProject(const QString &name = "Counter")
    {
        auto *preview = visible<BlueprintSuggestionDialog>();
        if (!preview) return nullptr;
        button(preview, "suggestionApply")->click();
        auto *project = visible<BlueprintV2ProjectDialog>();
        if (!project) return nullptr;
        project->setDirectory(parent.path());
        project->findChild<QLineEdit *>("v2ProjectNameEdit")->setText(name);
        return project;
    }
};
}

class P2GDraftTest final : public QObject
{
    Q_OBJECT
    QTemporaryDir settings;

    void waitForSuggestion(Session &s)
    {
        // Stop at a terminal reader error instead of polling a closed progress
        // dialog until the Qt Test timeout hides the original problem.
        QTRY_VERIFY_WITH_TIMEOUT(s.visible<BlueprintSuggestionDialog>() || !s.feedback().isEmpty(), 45000);
        QVERIFY2(s.visible<BlueprintSuggestionDialog>(), qPrintable(s.feedback()));
    }

    void waitForDraft(Session &s)
    {
        waitForSuggestion(s);
        if (QTest::currentTestFailed()) return;
        auto *preview = s.visible<BlueprintSuggestionDialog>();
        auto *prompt = preview->findChild<QPlainTextEdit *>("suggestionPrompt");
        QTRY_VERIFY_WITH_TIMEOUT(!prompt->isReadOnly(), 45000);
        QVERIFY2(button(preview, "suggestionApply")->isEnabled(),
                 qPrintable(preview->findChild<QLabel *>("suggestionStatus")->text()));
    }

    void waitForCreation(Session &s)
    {
        QTRY_COMPARE_WITH_TIMEOUT(s.created.size(), 1, 45000);
        QVERIFY2(s.created.first().first().toBool(), qPrintable(s.window.statusBar()->currentMessage()));
        QTRY_COMPARE_WITH_TIMEOUT(s.applied.size(), 1, 45000);
    }

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName("P2GDraftTest");
        QCoreApplication::setApplicationName("P2GDraftTest");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        QVERIFY(QFile::exists(V2_NODE_EXECUTABLE));
        QVERIFY(QFile::exists(V2_READER_ENTRY));
    }

    void init() { QSettings().clear(); }

    void temporaryReaderFailureOffersRetryWithoutSaveRecovery()
    {
        Session s;
        QVERIFY(s.parent.isValid());
        QFile entry(s.parent.filePath("invalid-reader.cjs"));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        // Drain the request to ensure delivery before returning an invalid reply.
        const QByteArray script = "require('node:fs').readFileSync(0); process.stdout.write('{}');";
        QCOMPARE(entry.write(script), script.size());
        entry.close();
        s.window.setV2ReaderConfiguration(V2_NODE_EXECUTABLE, entry.fileName());
        s.describe(counter);
        QTRY_VERIFY_WITH_TIMEOUT(!s.feedback().isEmpty(), 20000);
        const auto feedback = s.feedback();
        QVERIFY2(feedback.contains("Try previewing again"), qPrintable(feedback));
        QVERIFY2(feedback.contains("Reader returned an invalid or uncorrelated reply."), qPrintable(feedback));
        QVERIFY(!feedback.contains("Save outcome unknown") && !feedback.contains("reload"));
        QCOMPARE(s.home->prompt(), counter);
        QVERIFY(button(s.home, "homePreview")->isEnabled());
        QVERIFY(!s.visible<QProgressDialog>() && !s.visible<BlueprintSuggestionDialog>());
        QVERIFY(s.created.isEmpty() && s.applied.isEmpty() && s.saved.isEmpty());
        QCOMPARE(s.clients, 0);
    }

    void cancelAndRetryKeepTheLatestDescription()
    {
        Session s;
        QVERIFY(s.home && s.home->isVisible());
        s.describe("  \n  ");
        QVERIFY(!s.feedback().isEmpty());
        QVERIFY(!s.visible<QProgressDialog>());
        s.describe(counter);
        auto *progress = s.visible<QProgressDialog>();
        QVERIFY(progress);
        progress->close();
        QCOMPARE(s.home->prompt(), counter);

        // The canceled reader can still be exiting. Its late completion must
        // not bring back the old description or open a second dialog.
        s.describe(QStringLiteral("做个应用"));
        waitForSuggestion(s);
        if (QTest::currentTestFailed()) return;
        auto *d = s.visible<BlueprintSuggestionDialog>();
        auto *prompt = d->findChild<QPlainTextEdit *>("suggestionPrompt");
        QTRY_VERIFY_WITH_TIMEOUT(!prompt->isReadOnly(), 30000);
        QCOMPARE(prompt->toPlainText(), QStringLiteral("做个应用"));
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        QVERIFY(!d->findChild<QLabel *>("suggestionStatus")->text().isEmpty());
        prompt->setPlainText(counter);
        button(d, "suggestionLocal")->click();
        waitForDraft(s);
        if (QTest::currentTestFailed()) return;
        const auto revised = QStringLiteral("按钮计数器，初始值 8，每次加 35");
        prompt->setPlainText(revised);
        QVERIFY(d->verifiedPreview().isEmpty());
        QVERIFY(!button(d, "suggestionApply")->isEnabled());
        button(d, "suggestionCancel")->click();
        QCOMPARE(s.home->prompt(), revised);
        QVERIFY(!s.visible<BlueprintV2ProjectDialog>());

        // Choosing AI on the home screen performs only the local preflight.
        // Canceling the explicit send prompt must still allow a local retry.
        s.home->setUseAi(true);
        button(s.home, "homePreview")->click();
        waitForSuggestion(s);
        if (QTest::currentTestFailed()) return;
        d = s.visible<BlueprintSuggestionDialog>();
        prompt = d->findChild<QPlainTextEdit *>("suggestionPrompt");
        QTRY_VERIFY_WITH_TIMEOUT(s.visible<QMessageBox>() || !prompt->isReadOnly(), 45000);
        auto *confirm = s.visible<QMessageBox>();
        QVERIFY2(confirm, qPrintable(d->findChild<QLabel *>("suggestionStatus")->text()));
        QCOMPARE(confirm->objectName(), QStringLiteral("suggestionSendConfirmation"));
        QVERIFY(confirm->detailedText().contains(revised));
        QCOMPARE(confirm->defaultButton(), confirm->button(QMessageBox::Cancel));
        QCOMPARE(s.clients, 0);
        confirm->button(QMessageBox::Cancel)->click();
        d = s.visible<BlueprintSuggestionDialog>();
        QVERIFY(d && !button(d, "suggestionApply")->isEnabled());
        QCOMPARE(d->prompt(), revised);
        button(d, "suggestionLocal")->click();
        waitForDraft(s);
        if (QTest::currentTestFailed()) return;
        const auto revisedSource = d->verifiedPreview()["readResult"].toObject()["sourceText"].toString();
        QVERIFY(revisedSource.contains("at 8") && revisedSource.contains("increment by 35"));
        auto *project = s.chooseProject();
        QVERIFY(project);
        project->reject();
        QCOMPARE(s.home->prompt(), revised);
        QVERIFY(!s.home->useAi());
        QVERIFY(!s.window.isV2Mode());
        QVERIFY(s.created.isEmpty() && s.applied.isEmpty() && s.saved.isEmpty());
        QVERIFY(QDir(s.parent.path()).isEmpty());
        QCOMPARE(s.clients, 0);
    }

    void confirmingTheCounterCreatesOneUnsavedUndoStep()
    {
        Session s;
        s.describe(counter);
        waitForDraft(s);
        if (QTest::currentTestFailed()) return;
        auto *d = s.visible<BlueprintSuggestionDialog>();
        const auto preview = d->verifiedPreview()["readResult"].toObject()["document"].toObject();
        QCOMPARE(d->findChild<QTableWidget *>("suggestionChanges")->rowCount(), 9);
        QVERIFY(!d->findChild<QGraphicsView *>("suggestionCanvas")->scene()->items().isEmpty());
        QVERIFY(!s.window.isV2Mode());
        QVERIFY(!QFile::exists(s.file()));
        auto *project = s.chooseProject();
        QVERIFY(project);
        auto *create = button(project, "v2ProjectDialogAcceptButton");
        QTRY_VERIFY_WITH_TIMEOUT(create->isEnabled(), 30000);
        // Picking a different library after reviewing a proposal must not
        // replay it against a new trust bundle or create a directory.
        auto *library = project->findChild<QComboBox *>("v2ProjectLibrarySource");
        library->setCurrentIndex(library->findData("original"));
        QTRY_VERIFY_WITH_TIMEOUT(create->isEnabled(), 30000);
        create->click();
        QTRY_VERIFY(project->isVisible());
        QVERIFY(!QFile::exists(s.file()));
        QVERIFY(s.created.isEmpty());
        library->setCurrentIndex(library->findData("builtin"));
        QTRY_VERIFY_WITH_TIMEOUT(create->isEnabled(), 30000);
        create->click();
        waitForCreation(s);
        if (QTest::currentTestFailed()) return;
        QVERIFY2(s.applied.first().first().toBool(), qPrintable(s.window.statusBar()->currentMessage()));
        QVERIFY(s.window.isV2Mode());
        QVERIFY(!s.home->isVisible());
        QVERIFY(s.window.isV2SemanticModified());
        QVERIFY(s.window.canUndoV2());
        QVERIFY(!s.window.isV2GenerationAvailable());
        const auto baseline = readFile(s.file());
        const auto empty = QJsonDocument::fromJson(baseline).object();
        QCOMPARE(empty["projectName"].toString(), QStringLiteral("Counter"));
        QVERIFY(empty["nodes"].toArray().isEmpty());
        auto expected = preview;
        expected["projectId"] = empty["projectId"];
        expected["projectName"] = empty["projectName"];
        const auto original = s.window.v2AcceptedSourceText();
        QCOMPARE(QJsonDocument::fromJson(original.toUtf8()).object(), expected);
        QVERIFY(original.contains("at 8") && original.contains("increment by 20"));
        QVERIFY(s.saved.isEmpty());
        QVERIFY(!QFile::exists(s.parent.filePath("Counter/workspace/CMakeLists.txt")));

        // Continue from the unsaved draft through project chat. The follow-up
        // changes only the increment, and is a separate undo step.
        auto *bubble = s.window.findChild<QWidget *>("p2gChatBubble");
        QVERIFY(bubble);
        QCOMPARE(bubble->property("plainText").toString(), counter);
        auto *input = s.window.findChild<QPlainTextEdit *>("p2gChatInput");
        auto *send = button(&s.window, "p2gChatSend");
        QVERIFY(input && send);
        const auto followUp = QStringLiteral("把步长改为 35");
        input->setPlainText(followUp);
        QVERIFY(send->isEnabled());
        send->click();
        d = s.visible<BlueprintSuggestionDialog>();
        QVERIFY(d);
        QCOMPARE(d->prompt(), followUp);
        waitForDraft(s);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(s.window.v2AcceptedSourceText(), original);
        button(d, "suggestionApply")->click();
        QVERIFY(input->toPlainText().isEmpty());
        auto edited = original;
        edited.replace("increment by 20", "increment by 35");
        QCOMPARE(s.window.v2AcceptedSourceText(), edited);
        QCOMPARE(readFile(s.file()), baseline);
        s.window.undoV2();
        QCOMPARE(s.window.v2AcceptedSourceText(), original);
        s.window.undoV2();
        QCOMPARE(s.window.v2AcceptedSourceText().toUtf8(), baseline);
        QVERIFY(!s.window.isV2SemanticModified());
        QVERIFY(!s.window.canUndoV2());
        s.window.redoV2();
        s.window.redoV2();
        QCOMPARE(s.window.v2AcceptedSourceText(), edited);
        QVERIFY(s.window.saveProject());
        QTRY_COMPARE_WITH_TIMEOUT(s.saved.size(), 1, 30000);
        QVERIFY(s.saved.first().first().toBool());
        QCOMPARE(readFile(s.file()), edited.toUtf8());
        QCOMPARE(s.clients, 0);
    }

    void cancelingTheTransitionProtectsTheOpenProject()
    {
        Session s;
        s.describe(counter);
        waitForDraft(s);
        if (QTest::currentTestFailed()) return;
        auto *project = s.chooseProject();
        QVERIFY(project);
        auto *create = button(project, "v2ProjectDialogAcceptButton");
        QTRY_VERIFY_WITH_TIMEOUT(create->isEnabled(), 30000);
        create->click();
        waitForCreation(s);
        if (QTest::currentTestFailed()) return;
        QVERIFY(s.applied.first().first().toBool());
        const auto disk = readFile(s.file());
        const auto draft = s.window.v2AcceptedSourceText();
        auto *home = s.window.findChild<QAction *>("homeAction");
        auto *save = s.window.findChild<QAction *>("saveProjectAction");
        auto *check = s.window.findChild<QAction *>("saveAndCheckAction");
        auto *suggest = s.window.findChild<QAction *>("suggestBlueprintAction");
        QVERIFY(home && home->isEnabled());
        QVERIFY(save && check && suggest);
        QVERIFY(save->isEnabled() && check->isEnabled() && suggest->isEnabled());
        home->trigger();
        QTRY_VERIFY(s.home->isVisible());
        QSignalSpy saves(save, &QAction::triggered);
        QSignalSpy checks(check, &QAction::triggered);
        QSignalSpy suggestions(suggest, &QAction::triggered);
        const auto blocked = [&] {
            return !save->isEnabled() && !check->isEnabled() && !suggest->isEnabled();
        };
        QVERIFY(blocked());
        auto *input = s.home->findChild<QPlainTextEdit *>("homePrompt");
        QVERIFY(input);
        QTest::keyClick(input, Qt::Key_S, Qt::ControlModifier);
        QTest::keyClick(input, Qt::Key_F5);
        for (auto *action : {save, check, suggest}) action->trigger();
        QVERIFY(saves.isEmpty() && checks.isEmpty() && suggestions.isEmpty());
        QVERIFY(!s.visible<BlueprintSuggestionDialog>());
        QVERIFY(s.window.isV2SemanticModified());
        QCOMPARE(readFile(s.file()), disk);
        for (const bool replace : {false, true}) {
            s.describe("Read a list of files, deduplicate, sort by name and display the results");
            waitForDraft(s);
            if (QTest::currentTestFailed()) return;
            project = s.chooseProject("Other");
            QVERIFY(project);
            create = button(project, "v2ProjectDialogAcceptButton");
            QTRY_VERIFY_WITH_TIMEOUT(create->isEnabled(), 30000);
            const auto folder = s.parent.filePath("Other/blueprint");
            const auto moved = s.parent.filePath("Other/moved");
            bool answered = false;
            QTimer::singleShot(0, &s.window, [&] {
                auto *box = s.window.findChild<QMessageBox *>("unsavedBlueprintChangesDialog");
                if (!box) return;
                if (!replace) {
                    answered = true;
                    box->reject();
                    return;
                }
                // Swap the reserved blueprint directory while the current
                // project is awaiting a discard decision. Neither may be used.
                auto *discard = button(box, "discardBlueprintChangesButton");
                answered = discard && QDir().rename(folder, moved) && QDir().mkdir(folder);
                if (answered) discard->click();
                else box->reject();
            });
            create->click();
            QVERIFY(answered);
            QTRY_COMPARE_WITH_TIMEOUT(s.created.size(), replace ? 3 : 2, 30000);
            QVERIFY(!s.created.last().first().toBool());
            QCOMPARE(s.window.v2AcceptedSourceText(), draft);
            QVERIFY(s.window.canUndoV2());
            QCOMPARE(readFile(s.file()), disk);
            if (replace) {
                QVERIFY(QDir(folder).exists() && QDir(folder).isEmpty());
                QVERIFY(QDir(moved).exists() && QDir(moved).isEmpty());
                QVERIFY(ProjectPaths::managedRoot(folder).isEmpty());
            } else {
                QVERIFY(!QFile::exists(s.parent.filePath("Other")));
            }
            QCOMPARE(s.applied.size(), 1);
            QVERIFY(s.saved.isEmpty());
            QCOMPARE(s.clients, 0);
            QVERIFY(blocked());
        }

        auto *resume = button(s.home, "homeReturn");
        QVERIFY(resume && resume->isVisible() && resume->isEnabled());
        resume->click();
        QTRY_VERIFY(!s.home->isVisible() && save->isEnabled() && check->isEnabled() && suggest->isEnabled());
        suggest->trigger();
        auto *dialog = s.visible<BlueprintSuggestionDialog>();
        QVERIFY(dialog);
        dialog->reject();
        QCOMPARE(suggestions.size(), 1);
        QCOMPARE(s.window.v2AcceptedSourceText(), draft);
        QCOMPARE(readFile(s.file()), disk);
    }

    void aMovedChildDoesNotIdentifyAReplacementProjectRoot()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        const auto root = parent.filePath("Project");
        const auto moved = parent.filePath("Moved");
        const auto child = parent.filePath("Project/blueprint");
        {
            ProjectPaths paths;
            QVERIFY(!paths.isCurrent());
            QString error;
            QVERIFY2(paths.create(parent.path(), "Project", &error), qPrintable(error));
            QVERIFY(paths.isCurrent());
            QVERIFY(QDir().rename(root, moved));
            QVERIFY(QDir().mkdir(root));
            QVERIFY(QDir().rename(parent.filePath("Moved/blueprint"), child));
            QVERIFY(!paths.isCurrent());
            paths.commit();
            QVERIFY(ProjectPaths::managedRoot(child).isEmpty());
        }
        // A failed commit must not remove directories under the new owner.
        QVERIFY(QDir(child).exists());
    }

    void externalChangeDuringReplayInvalidatesConfirmation()
    {
        Session s;
        s.describe(counter);
        waitForDraft(s);
        if (QTest::currentTestFailed()) return;
        auto *project = s.chooseProject();
        QVERIFY(project);
        auto *create = button(project, "v2ProjectDialogAcceptButton");
        QTRY_VERIFY_WITH_TIMEOUT(create->isEnabled(), 30000);
        QByteArray changed;
        connect(&s.window, &MainWindow::v2CreateFinished, &s.window, [&](bool ok) {
            if (!ok) return;
            changed = readFile(s.file()) + " ";
            QFile file(s.file());
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(changed), changed.size());
        }, Qt::QueuedConnection);
        create->click();
        waitForCreation(s);
        if (QTest::currentTestFailed()) return;
        QVERIFY(!changed.isEmpty());
        QVERIFY(!s.applied.first().first().toBool());
        QVERIFY(!s.window.isV2SemanticModified());
        QVERIFY(!s.window.canUndoV2());
        QCOMPARE(readFile(s.file()), changed);
        QCOMPARE(s.clients, 0);
    }
};

QTEST_MAIN(P2GDraftTest)
#include "tst_p2g_draft.moc"
