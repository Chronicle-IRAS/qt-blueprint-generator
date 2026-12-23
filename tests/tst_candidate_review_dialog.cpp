#include "app/candidate_review_dialog.h"
#include "app/review_diff_widget.h"
#include "generation/project_scaffolder.h"

#include <QFile>
#include <QAbstractButton>
#include <QComboBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QLabel>
#include <QTranslator>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTimer>
#include <QtTest>

namespace {
class ReviewTranslator final : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *source, const char *, int) const override {
        return QByteArray(context) == "CandidateReviewDialog" ? QString("translated: ") + QString::fromUtf8(source) : QString();
    }
};
BlueprintDocument blueprint()
{
    BlueprintDocument d;
    d.projectId = "review-project";
    d.projectName = "Review";
    d.target = "qt6-widgets-cpp17-cmake";
    d.nodes = {{"start", NodeType::Start, "Start"},
               {"logic", NodeType::LogicModule, "Logic", "Compute a result"},
               {"end", NodeType::End, "End"}};
    d.edges = {{"a", "start", "logic", {}}, {"b", "logic", "end", {}}};
    return d;
}
const QString path = "src/modules/logic/implementation/worker.cpp";
const QString secondPath = "tests/logic/worker.cpp";
GenerationResult candidate()
{
    return {"logic", "A candidate summary", {{path, {}, "// candidate\n"},
                                             {secondPath, {}, "int main() { return 0; }\n"}}};
}
QByteArray read(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}
bool write(const QString &path, const QByteArray &content)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(content) == content.size();
}
bool prepare(const QString &workspace)
{
    return ProjectScaffolder::create(blueprint(), workspace)
        && GenerationService::persistCandidate(workspace, "review", candidate(), "fake", "prompt");
}
QString currentPath(const QString &workspace) { return workspace + "/generated-project/" + path; }
QString state(const QString &workspace, const QString &file = path)
{
    return QJsonDocument::fromJson(read(workspace + "/generation-manifest.json")).object()
        .value("batches").toObject().value("review").toObject().value("files").toObject()
        .value(file).toObject().value("state").toString();
}
void answerNextQuestion(QMessageBox::StandardButton answer)
{
    QTimer::singleShot(0, [answer] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (box && box->button(answer)) box->button(answer)->click();
    });
}
}

class CandidateReviewDialogTest final : public QObject
{
    Q_OBJECT
private slots:
    void codeDraftRequiresExplicitDiscard_data()
    {
        QTest::addColumn<QByteArray>("action");
        for (const auto *name : {"acceptCandidateButton", "rejectCandidateButton", "cancelRemainingButton", "close"})
            QTest::newRow(name) << QByteArray(name);
    }
    void codeDraftRequiresExplicitDiscard()
    {
        QFETCH(QByteArray, action);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *tabs = dialog.findChild<QTabWidget *>("reviewViewTabs");
        auto *button = dialog.findChild<QPushButton *>(action.constData());
        QVERIFY(files && editor && tabs && (button || action == "close"));
        tabs->setCurrentIndex(1);
        editor->setPlainText("// keep this draft");
        if (action == "cancelRemainingButton" || action == "close") files->setCurrentRow(1);
        tabs->setCurrentIndex(0);
        const auto before = read(dir.filePath("generation-manifest.json"));
        const auto metadata = read(dir.filePath("reviews/logic.json"));
        const auto act = [&] {
            if (action == "close") QTest::keyClick(&dialog, Qt::Key_Escape);
            else button->click();
        };
        bool safeChoice = false;
        QTimer::singleShot(0, &dialog, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                safeChoice = box->button(QMessageBox::No) && box->defaultButton() == box->button(QMessageBox::No)
                    && box->button(QMessageBox::No)->text().contains("draft", Qt::CaseInsensitive)
                    && box->button(QMessageBox::Yes)->text().contains("Discard")
                    && (box->text() + box->informativeText()).contains(path);
                box->reject();
            }
        });
        act();
        QVERIFY(safeChoice);
        QVERIFY(dialog.isVisible());
        QCOMPARE(files->currentRow(), 0);
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(editor->toPlainText(), QString("// keep this draft"));
        QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
        QCOMPARE(read(dir.filePath("reviews/logic.json")), metadata);
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        answerNextQuestion(QMessageBox::Yes);
        act();
        if (action == "close") {
            QVERIFY(!dialog.isVisible());
            QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
        } else {
            const bool accept = action == "acceptCandidateButton";
            QCOMPARE(state(dir.path()), accept ? QString("accepted") : QString("rejected"));
            QCOMPARE(state(dir.path(), secondPath), action == "cancelRemainingButton" ? QString("rejected") : QString("pending"));
            QCOMPARE(read(currentPath(dir.path())), accept ? QByteArray("// candidate\n") : QByteArray());
        }
    }

    void codeDraftFollowsFileAndVersion()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        QVERIFY(ReviewStore::submit(dir.path(), *session));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "newer", candidate(), "fake", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "newer", candidate()));
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *versions = dialog.findChild<QComboBox *>("reviewVersionCombo");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(files && versions && editor);
        files->setCurrentRow(1);
        editor->clear(); // A deliberate deletion is also a draft.
        files->setCurrentRow(0);
        versions->setCurrentIndex(0);
        answerNextQuestion(QMessageBox::No);
        QVERIFY(!dialog.close());
        QCOMPARE(versions->currentIndex(), 1);
        QCOMPARE(files->currentRow(), 1);
        QVERIFY(editor->toPlainText().isEmpty());
        QVERIFY(files->currentItem()->text().contains("draft", Qt::CaseInsensitive));
        QVERIFY(!QFile::exists(dir.filePath("generated-project/" + secondPath)));
    }

    void restoredOrAppliedDraftNeedsNoPrompt()
    {
        QTemporaryDir dir;
        auto result = candidate();
        result.files[1].content = "int main() { return 0; }\r\n";
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        auto session = ReviewStore::openInitial(dir.path(), "review", result, "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(files && editor);
        bool prompted = false;
        QTimer::singleShot(0, &dialog, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                prompted = true;
                box->reject();
            }
        });
        editor->setPlainText("// edited");
        files->setCurrentRow(1);
        const auto original = editor->toPlainText();
        editor->clear();
        editor->setPlainText(original);
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(state(dir.path(), secondPath), QString("accepted"));
        QCOMPARE(read(dir.filePath("generated-project/" + secondPath)), result.files[1].content.toUtf8());
        files->setCurrentRow(0);
        dialog.findChild<QPushButton *>("editAcceptCandidateButton")->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// edited"));
        QVERIFY(dialog.close());
        QVERIFY(!prompted);
    }

    void draftChangedWhileConfirmingOriginal()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        editor->setPlainText("// first edit");
        QTimer::singleShot(0, &dialog, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                editor->setPlainText("// replacement");
                box->button(QMessageBox::Yes)->click();
            }
        });
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(editor->toPlainText(), QString("// replacement"));
        QCOMPARE(state(dir.path()), QString("pending"));
        QVERIFY(!QFile::exists(currentPath(dir.path())));

        // An invalidated review can still return to the read-only draft for copying.
        dialog.invalidateContext();
        QTimer::singleShot(0, &dialog, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                QTest::keyClick(box, Qt::Key_Escape);
        });
        QVERIFY(!dialog.close());
        QVERIFY(editor->isVisible() && editor->isReadOnly());
        editor->selectAll();
        QCOMPARE(editor->textCursor().selectedText(), QString("// replacement"));
        answerNextQuestion(QMessageBox::Yes);
        QVERIFY(dialog.close());
        QCOMPARE(state(dir.path()), QString("pending"));
        QVERIFY(!QFile::exists(currentPath(dir.path())));
    }

    void resolvedEditorsMatchDecision_data()
    {
        QTest::addColumn<QByteArray>("action");
        for (const auto *name : {"editAcceptCandidateButton", "acceptCandidateButton", "rejectCandidateButton"})
            QTest::newRow(name) << QByteArray(name);
    }

    void resolvedEditorsMatchDecision()
    {
        QFETCH(QByteArray, action);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.show();
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *current = dialog.findChild<QPlainTextEdit *>("currentEditor");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *diff = dialog.findChild<ReviewDiffWidget *>("reviewDiffView");
        auto *button = dialog.findChild<QPushButton *>(action.constData());
        QVERIFY(files && current && editor && diff && button);
        const auto original = editor->toPlainText();
        const auto anchorLines = diff->candidateLineCount();
        const QString edited = "// local edit\n// extra lines\n// stay local\n";
        editor->setPlainText(edited);
        const bool applyEdit = action == "editAcceptCandidateButton";
        const bool rejected = action == "rejectCandidateButton";
        if (!applyEdit) answerNextQuestion(QMessageBox::Yes);
        button->click();
        const auto resolved = applyEdit ? edited : original;
        const auto formal = rejected ? QString() : resolved;
        QCOMPARE(read(currentPath(dir.path())), formal.toUtf8());
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) {
                files->setCurrentRow(1);
                files->setCurrentRow(0);
            }
            QVERIFY(current->isReadOnly() && editor->isReadOnly());
            QCOMPARE(current->toPlainText(), formal);
            QCOMPARE(editor->toPlainText(), resolved);
            QCOMPARE(diff->candidateLineCount(), anchorLines);
            QVERIFY(!files->currentItem()->text().contains("draft", Qt::CaseInsensitive));
        }
        QCOMPARE(read(dir.filePath("candidates/review/logic/" + path)), original.toUtf8());
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
    }

    void externalAcceptanceCannotContinueAfterVersionSwitch()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        QVERIFY(ReviewStore::submit(dir.path(), *session));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "newer", candidate(), "fake", "prompt"));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *session, "newer", candidate()));
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog first(blueprint(), dir.path(), review);
        CandidateReviewDialog second(blueprint(), dir.path(), review);
        first.setFollowingGenerationPending(true);
        first.show();
        auto *editor = first.findChild<QPlainTextEdit *>("candidateEditor");
        auto *current = first.findChild<QPlainTextEdit *>("currentEditor");
        auto *versions = first.findChild<QComboBox *>("reviewVersionCombo");
        auto *finish = first.findChild<QPushButton *>("finishReviewButton");
        QVERIFY(editor && current && versions && finish);
        editor->setPlainText("// first window only");
        auto *accept = second.findChild<QPushButton *>("acceptCandidateButton");
        accept->click();
        second.findChild<QPushButton *>("nextPendingCandidateButton")->click();
        accept->click();
        QVERIFY(second.canContinueGeneration());
        QVERIFY(!first.canContinueGeneration());

        // Reloading file states from disk must not count as a local decision.
        versions->setCurrentIndex(0);
        versions->setCurrentIndex(1);
        QVERIFY(finish->isEnabled());
        QVERIFY(!first.canContinueGeneration());
        QVERIFY(!finish->text().contains("continue", Qt::CaseInsensitive));
        QCOMPARE(current->toPlainText(), QString("// candidate\n"));
        answerNextQuestion(QMessageBox::No);
        finish->click();
        QVERIFY(first.isVisible() && editor->isVisible() && editor->isReadOnly());
        QCOMPARE(editor->toPlainText(), QString("// first window only"));
        answerNextQuestion(QMessageBox::Yes);
        finish->click();
        QVERIFY(!first.isVisible());
        QVERIFY(!first.canContinueGeneration());
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
    }

    void pendingFileNavigationAndFinish()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        {
            CandidateReviewDialog dialog(blueprint(), dir.path(), review);
            dialog.show();
            auto *files = dialog.findChild<QListWidget *>("candidateFiles");
            auto *next = dialog.findChild<QPushButton *>("nextPendingCandidateButton");
            auto *finish = dialog.findChild<QPushButton *>("finishReviewButton");
            auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton");
            QVERIFY(files && next && finish && accept);
            QVERIFY(next->isEnabled() && !finish->isEnabled());
            QVERIFY(!next->autoDefault() && !finish->autoDefault());
            const auto before = read(dir.filePath("generation-manifest.json"));
            next->click();
            QCOMPARE(files->currentRow(), 1);
            next->click();
            QCOMPARE(files->currentRow(), 0);
            QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
            accept->click();
            accept->click();
            QCOMPARE(files->currentRow(), 0);
            QCOMPARE(state(dir.path(), secondPath), QString("pending"));
            QVERIFY(next->isEnabled() && !finish->isEnabled());
            QVERIFY(dialog.close());
        }
        CandidateReviewDialog resumed(blueprint(), dir.path(), review);
        resumed.show();
        auto *files = resumed.findChild<QListWidget *>("candidateFiles");
        auto *next = resumed.findChild<QPushButton *>("nextPendingCandidateButton");
        auto *finish = resumed.findChild<QPushButton *>("finishReviewButton");
        QCOMPARE(files->currentRow(), 1);
        QVERIFY(!next->isEnabled() && !finish->isEnabled());
        resumed.findChild<QPushButton *>("acceptCandidateButton")->click();
        QVERIFY(!next->isEnabled() && finish->isEnabled());
        QVERIFY(resumed.canContinueGeneration()); // The previous decision predated this window.
        QTest::keyClick(&resumed, Qt::Key_Return);
        QVERIFY(resumed.isVisible());
        finish->click();
        QVERIFY(!resumed.isVisible());
        QCOMPARE(state(dir.path(), secondPath), QString("accepted"));
    }

    void queueFinishRespectsDecisions_data()
    {
        QTest::addColumn<bool>("rejectOne");
        QTest::newRow("all accepted") << false;
        QTest::newRow("one rejected") << true;
    }

    void queueFinishRespectsDecisions()
    {
        QFETCH(bool, rejectOne);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        dialog.setFollowingGenerationPending(true);
        dialog.show();
        auto *next = dialog.findChild<QPushButton *>("nextPendingCandidateButton");
        auto *finish = dialog.findChild<QPushButton *>("finishReviewButton");
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton");
        auto *stop = dialog.findChild<QPushButton *>("stopFollowingGenerationButton");
        QVERIFY(next && finish && accept && stop);
        dialog.findChild<QPushButton *>(rejectOne ? "rejectCandidateButton" : "acceptCandidateButton")->click();
        next->click();
        QVERIFY(!finish->isEnabled());
        QVERIFY(!dialog.canContinueGeneration());
        accept->click();
        QVERIFY(dialog.isVisible() && finish->isEnabled());
        QCOMPARE(dialog.canContinueGeneration(), !rejectOne);
        QCOMPARE(finish->text().contains("continue", Qt::CaseInsensitive), !rejectOne);
        const auto before = read(dir.filePath("generation-manifest.json"));
        connect(&dialog, &CandidateReviewDialog::stopFollowingGenerationRequested, &dialog,
                [&] { dialog.setFollowingGenerationPending(false); });
        stop->click();
        QVERIFY(!finish->text().contains("continue", Qt::CaseInsensitive));
        dialog.invalidateContext();
        QVERIFY(!dialog.canContinueGeneration());
        finish->click();
        QVERIFY(!dialog.isVisible());
        QCOMPARE(read(dir.filePath("generation-manifest.json")), before);
    }

    void conflictIndicatorPersistsAndTranslates()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        QVERIFY(write(currentPath(dir.path()), "// manual\n"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        dialog.show();
        auto *indicator = dialog.findChild<QLabel *>("conflictIndicator");
        QVERIFY(indicator); QVERIFY(indicator->isVisible());
        const QString original = indicator->text();
        QVERIFY(original.contains("Conflict"));
        answerNextQuestion(QMessageBox::No);
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QVERIFY(indicator->isVisible());
        ReviewTranslator translator; QApplication::installTranslator(&translator);
        QEvent event(QEvent::LanguageChange); QApplication::sendEvent(&dialog, &event);
        QCOMPARE(indicator->text(), "translated: " + original);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        files->setCurrentRow(1); QVERIFY(!indicator->isVisible());
        files->setCurrentRow(0); QVERIFY(indicator->isVisible());
    }
    void statusRetranslatesWithoutLosingReviewState_data()
    {
        QTest::addColumn<QString>("action");
        for (const auto &action : {"accepted", "rejected", "invalidated", "refreshed", "error"})
            QTest::newRow(action) << QString(action);
    }
    void statusRetranslatesWithoutLosingReviewState()
    {
        QFETCH(QString, action);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        editor->setPlainText("// preserved draft\n");
        if (action == "accepted" || action == "rejected" || action == "error")
            answerNextQuestion(QMessageBox::Yes);
        if (action == "accepted") dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        if (action == "rejected") dialog.findChild<QPushButton *>("rejectCandidateButton")->click();
        if (action == "invalidated") dialog.invalidateContext();
        if (action == "refreshed") {
            answerNextQuestion(QMessageBox::Yes);
            dialog.findChild<QPushButton *>("refreshPreviewButton")->click();
        }
        if (action == "error") {
            QVERIFY(write(currentPath(dir.path()), "// changed\n"));
            dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        }
        auto *status = dialog.findChild<QLabel *>("reviewStatus");
        const auto original = status->text(); QVERIFY(!original.isEmpty());
        const auto expected = action == "accepted" || action == "rejected"
            ? QString("// candidate\n") : QString("// preserved draft\n");
        QCOMPARE(editor->toPlainText(), expected);
        const auto manifestBefore = read(dir.path() + "/generation-manifest.json");
        ReviewTranslator translator; QApplication::installTranslator(&translator);
        QEvent event(QEvent::LanguageChange); QApplication::sendEvent(&dialog, &event);
        QCOMPARE(status->text(), "translated: " + original);
        QCOMPARE(editor->toPlainText(), expected);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        files->setCurrentRow(1); files->setCurrentRow(0);
        QCOMPARE(status->text(), "translated: " + original);
        QCOMPARE(read(dir.path() + "/generation-manifest.json"), manifestBefore);
        if (action == "invalidated" || action == "accepted" || action == "rejected")
            QVERIFY(!dialog.findChild<QPushButton *>("acceptCandidateButton")->isEnabled());
    }
    void showsFilesAndEditableDiff()
    {
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        QVERIFY(write(currentPath(dir.path()), "// manual\n"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *current = dialog.findChild<QPlainTextEdit *>("currentEditor");
        auto *next = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(files); QVERIFY(current); QVERIFY(next);
        QCOMPARE(files->count(), 2);
        QVERIFY(files->item(0)->text().contains(path));
        QVERIFY(current->isReadOnly()); QVERIFY(!next->isReadOnly());
        QCOMPARE(current->toPlainText(), QString("// manual\n"));
        QCOMPARE(next->toPlainText(), QString("// candidate\n"));
        QVERIFY(!current->extraSelections().isEmpty());
        QVERIFY(!next->extraSelections().isEmpty());
    }
    void acceptsOnlySelectedFile()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *button = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(button);
        button->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
    }
    void preservesDraftAcrossSelectionAndLanguageChange()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(editor);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles"); QVERIFY(files);
        editor->setPlainText("// draft\n");
        files->setCurrentRow(1); files->setCurrentRow(0);
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(&dialog, &languageChange);
        QCOMPARE(editor->toPlainText(), QString("// draft\n"));
        answerNextQuestion(QMessageBox::Yes);
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
        QCOMPARE(editor->toPlainText(), QString("// candidate\n"));
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
        dialog.findChild<QPushButton *>("cancelRemainingButton")->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
        QVERIFY(QFile::exists(dir.path() + "/candidates/review/logic/" + path));
    }
    void editThenAcceptRetainsOriginalCandidate()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(editor);
        editor->setPlainText("// edited\n");
        auto *button = dialog.findChild<QPushButton *>("editAcceptCandidateButton"); QVERIFY(button);
        button->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// edited\n"));
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), QByteArray("// candidate\n"));
    }
    void keyboardEditPreservesUnicodeAndOriginalCandidate_data()
    {
        QTest::addColumn<QChar>("character");
        QTest::addColumn<bool>("acceptEdited");
        QTest::newRow("nbsp-edited") << QChar(0x00a0) << true;
        QTest::newRow("line-separator-edited") << QChar(0x2028) << true;
        QTest::newRow("nbsp-original") << QChar(0x00a0) << false;
        QTest::newRow("line-separator-original") << QChar(0x2028) << false;
    }
    void keyboardEditPreservesUnicodeAndOriginalCandidate()
    {
        QFETCH(QChar, character);
        QFETCH(bool, acceptEdited);
        const auto original = (QStringLiteral("const char *s = \"a") + character
            + QStringLiteral("b\";\n")).toUtf8();
        auto result = candidate();
        result.files[0].content = QString::fromUtf8(original);
        QTemporaryDir dir;
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        dialog.show();
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(editor);
        auto *files = dialog.findChild<QListWidget *>("candidateFiles"); QVERIFY(files);
        editor->setFocus();
        editor->moveCursor(QTextCursor::End);
        QTest::keyClicks(editor, "//x");
        files->setCurrentRow(1);
        files->setCurrentRow(0);
        ReviewTranslator translator;
        QApplication::installTranslator(&translator);
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(&dialog, &languageChange);
        auto *button = dialog.findChild<QPushButton *>(acceptEdited
            ? "editAcceptCandidateButton" : "acceptCandidateButton"); QVERIFY(button);
        if (!acceptEdited) answerNextQuestion(QMessageBox::Yes);
        button->click();
        QCOMPARE(read(currentPath(dir.path())), acceptEdited ? original + "//x" : original);
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), original);
    }
    void diffHighlightsUnicodeDifferences_data()
    {
        QTest::addColumn<QChar>("character");
        QTest::addColumn<QChar>("replacement");
        QTest::newRow("nbsp-versus-space") << QChar(0x00a0) << QChar(' ');
        QTest::newRow("line-separator-versus-newline") << QChar(0x2028) << QChar('\n');
    }
    void diffHighlightsUnicodeDifferences()
    {
        QFETCH(QChar, character);
        QFETCH(QChar, replacement);
        const auto source = QStringLiteral("const char *s = \"a") + character
            + QStringLiteral("b\";\n");
        auto result = candidate();
        result.files[0].content = source;
        QTemporaryDir dir;
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        auto currentSource = source;
        currentSource.replace(character, replacement);
        QVERIFY(write(currentPath(dir.path()), currentSource.toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        auto *current = dialog.findChild<QPlainTextEdit *>("currentEditor"); QVERIFY(current);
        auto *next = dialog.findChild<QPlainTextEdit *>("candidateEditor"); QVERIFY(next);
        QVERIFY(!current->extraSelections().isEmpty());
        QVERIFY(!next->extraSelections().isEmpty());
    }
    void rejectsAndCancelsWithoutWritingProject()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *reject = dialog.findChild<QPushButton *>("rejectCandidateButton"); QVERIFY(reject);
        reject->click();
        QCOMPARE(state(dir.path()), QString("rejected"));
        auto *cancel = dialog.findChild<QPushButton *>("cancelRemainingButton"); QVERIFY(cancel);
        cancel->click();
        QCOMPARE(state(dir.path(), secondPath), QString("rejected"));
        QVERIFY(!QFile::exists(currentPath(dir.path())));
    }
    void staleWindowCannotResolveAnotherReviewersFeedback_data()
    {
        QTest::addColumn<QByteArray>("buttonName");
        QTest::addColumn<bool>("submitted");
        for (const auto *name : {"acceptCandidateButton", "editAcceptCandidateButton",
                                 "rejectCandidateButton", "cancelRemainingButton"}) {
            QTest::addRow("draft-%s", name) << QByteArray(name) << false;
            QTest::addRow("submitted-%s", name) << QByteArray(name) << true;
        }
    }

    void staleWindowCannotResolveAnotherReviewersFeedback()
    {
        QFETCH(QByteArray, buttonName);
        QFETCH(bool, submitted);
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto other = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(other);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *other;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        auto *button = dialog.findChild<QPushButton *>(buttonName.constData());
        auto *status = dialog.findChild<QLabel *>("reviewStatus");
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        QVERIFY(button && button->isEnabled() && status && editor);
        editor->setPlainText("// unfinished local edit");

        // A second reviewer saves a comment while the first window still shows
        // its original preview. The generation and file hashes are unchanged.
        const auto file = other->versions.constLast().files.constLast();
        const ReviewAnchor anchor{"review", file.relativePath, file.candidateSha256, 1, 1};
        QVERIFY(ReviewStore::saveComment(dir.path(), *other, anchor, "Please revise this"));
        if (submitted) QVERIFY(ReviewStore::submit(dir.path(), *other));
        const auto manifest = read(dir.filePath("generation-manifest.json"));
        const auto metadata = read(dir.filePath("reviews/logic.json"));
        QVERIFY(!manifest.isEmpty() && !metadata.isEmpty());
        button->click();
        QCOMPARE(read(dir.filePath("generation-manifest.json")), manifest);
        QCOMPARE(read(dir.filePath("reviews/logic.json")), metadata);
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        QVERIFY(!QFile::exists(dir.filePath("generated-project/" + secondPath)));
        QVERIFY2(status->text().contains("resume the latest review"), qPrintable(status->text()));
        auto *banner = dialog.findChild<QLabel *>("reviewBanner");
        QVERIFY(banner && !banner->isHidden());
        QVERIFY2(banner->text().contains("Copy") && banner->text().contains("Draft Editor"),
                 qPrintable(banner->text()));
        QVERIFY(!button->isEnabled());
        QVERIFY(editor->isReadOnly());
        QCOMPARE(editor->toPlainText(), QStringLiteral("// unfinished local edit"));
        if (!submitted) QVERIFY(ReviewStore::submit(dir.path(), *other));
        QVERIFY(ReviewStore::verifySubmission(dir.path(), *other));
    }

    void deletedDraftStillRequiresReopeningTheReview()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto other = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(other);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *other;
        CandidateReviewDialog stale(blueprint(), dir.path(), review);
        auto *reject = stale.findChild<QPushButton *>("rejectCandidateButton");
        QVERIFY(reject && reject->isEnabled());

        // The comment list returns to its original state, but the revision changed.
        const auto file = other->versions.constLast().files.constFirst();
        const ReviewAnchor anchor{"review", file.relativePath, file.candidateSha256, 1, 1};
        QVERIFY(ReviewStore::saveComment(dir.path(), *other, anchor, "Temporary comment"));
        QCOMPARE(other->comments.size(), 1);
        const QString commentId = other->comments.constFirst().id;
        QVERIFY(ReviewStore::deleteComment(dir.path(), *other, commentId));
        QVERIFY(other->comments.isEmpty());
        QVERIFY(other->revision > review.session.revision);

        reject->click();
        QVERIFY(!reject->isEnabled());
        QCOMPARE(state(dir.path()), QString("pending"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
        stale.close();

        const auto latest = ReviewStore::loadLatest(dir.path(), "logic");
        QVERIFY(latest);
        review.session = *latest;
        CandidateReviewDialog reopened(blueprint(), dir.path(), review);
        auto *accept = reopened.findChild<QPushButton *>("acceptCandidateButton");
        auto *cancel = reopened.findChild<QPushButton *>("cancelRemainingButton");
        QVERIFY(accept && accept->isEnabled() && cancel);
        accept->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
        QVERIFY(cancel->isEnabled());
        cancel->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("rejected"));
    }

    void staleWindowCannotCancelFullyAcceptedBatch()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        const auto session = ReviewStore::openInitial(dir.path(), "review", candidate(), "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog stale(blueprint(), dir.path(), review);
        CandidateReviewDialog other(blueprint(), dir.path(), review);
        auto *cancel = stale.findChild<QPushButton *>("cancelRemainingButton");
        auto *status = stale.findChild<QLabel *>("reviewStatus");
        auto *accept = other.findChild<QPushButton *>("acceptCandidateButton");
        auto *files = other.findChild<QListWidget *>("candidateFiles");
        QVERIFY(cancel && status && accept && files);
        QCOMPARE(files->count(), 2);
        for (int row = 0; row < files->count(); ++row) {
            files->setCurrentRow(row);
            QVERIFY(accept->isEnabled());
            accept->click();
        }
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("accepted"));

        // Accepting files updates the manifest without advancing the review revision.
        const auto manifest = read(dir.filePath("generation-manifest.json"));
        const auto batch = QJsonDocument::fromJson(manifest).object()
            .value("batches").toObject().value("review").toObject();
        QCOMPARE(batch.value("state").toString(), QString("active"));
        QVERIFY(cancel->isEnabled());
        cancel->click();
        QCOMPARE(read(dir.filePath("generation-manifest.json")), manifest);
        QVERIFY(!cancel->isEnabled());
        QVERIFY2(status->text().contains("Review changed"), qPrintable(status->text()));
    }

    void conflictRequiresExplicitConfirmation()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        QVERIFY(write(currentPath(dir.path()), "// manual\n"));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        answerNextQuestion(QMessageBox::No); accept->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// manual\n"));
        QCOMPARE(state(dir.path()), QString("pending"));
        answerNextQuestion(QMessageBox::Yes); accept->click();
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// candidate\n"));
    }
    void changedAfterPreviewRequiresRefreshAndNewAcceptance()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        QVERIFY(write(currentPath(dir.path()), "// changed after preview\n"));
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        accept->click();
        QCOMPARE(state(dir.path()), QString("pending"));
        QCOMPARE(read(currentPath(dir.path())), QByteArray("// changed after preview\n"));
        auto *refresh = dialog.findChild<QPushButton *>("refreshPreviewButton"); QVERIFY(refresh);
        answerNextQuestion(QMessageBox::No); refresh->click();
        QCOMPARE(dialog.findChild<QPlainTextEdit *>("currentEditor")->toPlainText(), QString());
        answerNextQuestion(QMessageBox::Yes); refresh->click();
        QCOMPARE(state(dir.path()), QString("pending"));
        answerNextQuestion(QMessageBox::Yes); accept->click();
        QCOMPARE(state(dir.path()), QString("accepted"));
    }
    void invalidationBlocksAccept()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        dialog.invalidateContext();
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        QVERIFY(!accept->isEnabled()); accept->click();
        QVERIFY(!QFile::exists(currentPath(dir.path())));
    }
    void blueprintMismatchAndProtectedEditsBlockAccept()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        auto changed = blueprint(); changed.projectName = "Changed";
        CandidateReviewDialog dialog(changed, dir.path(), "review", candidate());
        auto *accept = dialog.findChild<QPushButton *>("acceptCandidateButton"); QVERIFY(accept);
        accept->click();
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        CandidateReviewDialog second(blueprint(), dir.path(), "review", candidate());
        const auto protectedFile = dir.path() + "/generated-project/src/main.cpp";
        QVERIFY(write(protectedFile, "// manual protected file"));
        second.findChild<QPushButton *>("acceptCandidateButton")->click();
        QVERIFY(!QFile::exists(currentPath(dir.path())));
        QCOMPARE(read(protectedFile), QByteArray("// manual protected file"));
    }
    void closingAsksBeforeCancellingRemaining()
    {
        QTemporaryDir dir; QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        dialog.show();
        answerNextQuestion(QMessageBox::No); dialog.reject();
        QVERIFY(dialog.isVisible()); QCOMPARE(state(dir.path()), QString("pending"));
        answerNextQuestion(QMessageBox::Yes); dialog.reject();
        QVERIFY(!dialog.isVisible()); QCOMPARE(state(dir.path()), QString("rejected"));
    }
};
QTEST_MAIN(CandidateReviewDialogTest)
#include "tst_candidate_review_dialog.moc"
