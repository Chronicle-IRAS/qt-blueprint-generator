#include "app/candidate_review_dialog.h"
#include "app/review_diff_widget.h"
#include "generation/project_scaffolder.h"

#include <QFile>
#include <QAbstractButton>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QInputMethodEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QLabel>
#include <QTranslator>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QtTest>
#include <memory>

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
        const auto manifestBefore = read(dir.path() + "/generation-manifest.json");
        ReviewTranslator translator; QApplication::installTranslator(&translator);
        QEvent event(QEvent::LanguageChange); QApplication::sendEvent(&dialog, &event);
        QCOMPARE(status->text(), "translated: " + original);
        QCOMPARE(editor->toPlainText(), QString("// preserved draft\n"));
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
        dialog.findChild<QPushButton *>("acceptCandidateButton")->click();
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
        QTest::newRow("paragraph-separator-edited") << QChar(0x2029) << true;
        QTest::newRow("frame-start-edited") << QChar(0xfdd0) << true;
        QTest::newRow("frame-end-edited") << QChar(0xfdd1) << true;
        QTest::newRow("nbsp-original") << QChar(0x00a0) << false;
        QTest::newRow("line-separator-original") << QChar(0x2028) << false;
        QTest::newRow("paragraph-separator-original") << QChar(0x2029) << false;
        QTest::newRow("frame-start-original") << QChar(0xfdd0) << false;
        QTest::newRow("frame-end-original") << QChar(0xfdd1) << false;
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
        QTest::keyClick(editor, Qt::Key_Return, Qt::ShiftModifier); // A line break, not U+2028.
        files->setCurrentRow(1);
        files->setCurrentRow(0);
        ReviewTranslator translator;
        QApplication::installTranslator(&translator);
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(&dialog, &languageChange);
        auto *button = dialog.findChild<QPushButton *>(acceptEdited
            ? "editAcceptCandidateButton" : "acceptCandidateButton"); QVERIFY(button);
        button->click();
        QCOMPARE(read(currentPath(dir.path())), acceptEdited ? original + "//x\n" : original);
        QCOMPARE(state(dir.path()), QString("accepted"));
        QCOMPARE(state(dir.path(), secondPath), QString("pending"));
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), original);
    }
    void reviewDraftKeepsParagraphSeparatorsAcrossUndoAndFileSwitch()
    {
        QTemporaryDir dir;
        auto result = candidate();
        const auto original = QStringLiteral("\u2029\none\u2029two\u2028\u00a0\nthree\u2029");
        result.files[0].content = original;
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        const auto session = ReviewStore::openInitial(dir.path(), "review", result, "identity");
        QVERIFY(session);
        CandidateReviewDialog::ReviewIntegration review;
        review.session = *session;
        CandidateReviewDialog dialog(blueprint(), dir.path(), review);
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *accept = dialog.findChild<QPushButton *>("editAcceptCandidateButton");
        QVERIFY(editor && files && accept);
        QCOMPARE(files->currentRow(), 0);
        const auto label = files->item(0)->text();
        QVERIFY(label.contains(path));
        QVERIFY(!editor->document()->isModified());
        QVERIFY(!editor->document()->isUndoAvailable());

        editor->selectAll();
        editor->insertPlainText("replacement");
        editor->undo();
        QCOMPARE(files->item(0)->text(), label);
        QVERIFY(!editor->document()->isModified());

        // A new paragraph next to a literal U+2029 must still become a real LF.
        auto cursor = editor->textCursor();
        cursor.setPosition(1);
        cursor.insertBlock();
        files->setCurrentRow(1);
        files->setCurrentRow(0);
        // An input method can report the entire block as changed during preedit.
        editor->moveCursor(QTextCursor::Start);
        QInputMethodEvent preedit(QStringLiteral("ni"), {});
        QApplication::sendEvent(editor, &preedit);
        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("\u4f60"));
        QApplication::sendEvent(editor, &commit);
        // New U+2028 characters on either side of a U+2029 stay distinct.
        editor->insertPlainText(QStringLiteral("\u2028"));
        editor->moveCursor(QTextCursor::End);
        editor->insertPlainText(QStringLiteral("\u2028//x"));
        QVERIFY(accept->isEnabled());
        accept->click();
        auto expected = original;
        expected.insert(1, '\n');
        expected.prepend(QStringLiteral("\u4f60\u2028"));
        expected.append(QStringLiteral("\u2028//x"));
        QCOMPARE(read(currentPath(dir.path())), expected.toUtf8());
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), original.toUtf8());
    }
    void insertedParagraphSeparatorSurvivesUndoRedoAndFileSwitch_data()
    {
        QTest::addColumn<bool>("inputMethod");
        QTest::addColumn<QString>("inserted");
        const auto paragraph = QStringLiteral("x\u2029y\n");
        const auto mixed = QStringLiteral("x\ufdd1\u2029\ufdd0y\n\ufdd1");
        QTest::newRow("plain-text-mime") << false << paragraph;
        QTest::newRow("input-method") << true << paragraph;
        QTest::newRow("mixed-plain-text-mime") << false << mixed;
        QTest::newRow("mixed-input-method") << true << mixed;
    }
    void insertedParagraphSeparatorSurvivesUndoRedoAndFileSwitch()
    {
        QFETCH(bool, inputMethod);
        QFETCH(QString, inserted);
        QTemporaryDir dir;
        QVERIFY(prepare(dir.path()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", candidate());
        auto *editor = dialog.findChild<QPlainTextEdit *>("candidateEditor");
        auto *files = dialog.findChild<QListWidget *>("candidateFiles");
        auto *accept = dialog.findChild<QPushButton *>("editAcceptCandidateButton");
        QVERIFY(editor && files && accept);
        if (inputMethod) {
            QInputMethodEvent event;
            event.setCommitString(inserted);
            QApplication::sendEvent(editor, &event);
        } else {
            // Exercise plain-text MIME insertion without touching the system clipboard.
            QMimeData mime;
            mime.setText(inserted);
            const QPoint point = editor->cursorRect().center();
            QDragEnterEvent enter(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(editor->viewport(), &enter);
            QDropEvent drop(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(editor->viewport(), &drop);
            QVERIFY(drop.isAccepted());
        }
        editor->undo();
        QCOMPARE(editor->toPlainText(), candidate().files.first().content);
        editor->redo();
        files->setCurrentRow(1);
        files->setCurrentRow(0);
        editor->moveCursor(QTextCursor::End);
        editor->insertPlainText("//x");
        accept->click();
        const auto original = candidate().files.first().content.toUtf8();
        QCOMPARE(read(currentPath(dir.path())), inserted.toUtf8() + original + "//x");
        QCOMPARE(read(dir.path() + "/candidates/review/logic/" + path), original);
    }
    void diffHighlightsSourceLineAfterParagraphSeparator()
    {
        QTemporaryDir dir;
        auto result = candidate();
        result.files[0].content = QStringLiteral("a\u2029b\nnew");
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        QVERIFY(write(currentPath(dir.path()), QStringLiteral("a\u2029b\nold").toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        for (const char *name : {"currentEditor", "candidateEditor"}) {
            auto *editor = dialog.findChild<ReviewCodeEdit *>(name);
            QVERIFY(editor);
            QCOMPARE(editor->extraSelections().size(), 1);
            QCOMPARE(editor->extraSelections().first().cursor.position(), 4);
            auto block = editor->document()->begin();
            QCOMPARE(editor->lineNumberForBlock(block), 1);
            QCOMPARE(editor->lineNumberForBlock(block.next()), 0);
            QCOMPARE(editor->lineNumberForBlock(block.next().next()), 2);
        }
    }
    void diffHighlightsEveryBlockOfChangedSourceLine()
    {
        QTemporaryDir dir;
        auto result = candidate();
        result.files[0].content = QStringLiteral("a\u2029new\u2029text\nsame");
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        QVERIFY(write(currentPath(dir.path()), QStringLiteral("a\u2029old\nsame").toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        const auto positions = [&dialog](const char *name) {
            QList<int> starts;
            if (auto *editor = dialog.findChild<QPlainTextEdit *>(name)) {
                for (const auto &item : editor->extraSelections()) starts.append(item.cursor.position());
            }
            return starts;
        };
        QCOMPARE(positions("currentEditor"), QList<int>({0, 2}));
        QCOMPARE(positions("candidateEditor"), QList<int>({0, 2, 6}));
    }
    void repeatedEnterPreservesLiteralBoundaries_data()
    {
        QTest::addColumn<QChar>("literal");
        QTest::newRow("paragraph-separator") << QChar(0x2029);
        QTest::newRow("frame-start") << QChar(0xfdd0);
        QTest::newRow("frame-end") << QChar(0xfdd1);
    }
    void repeatedEnterPreservesLiteralBoundaries()
    {
        QFETCH(QChar, literal);
        const auto original = QStringLiteral("a") + literal + "b";
        ReviewCodeEdit editor;
        for (auto key : {Qt::Key_Return, Qt::Key_Enter}) {
            for (auto modifier : {Qt::NoModifier, Qt::ShiftModifier, Qt::KeypadModifier}) {
                // Insert before the literal, replace its neighbour, or replace the literal itself.
                for (auto range : {qMakePair(1, 1), qMakePair(0, 1), qMakePair(1, 2)}) {
                    editor.setSourceText(original);
                    auto cursor = editor.textCursor();
                    cursor.setPosition(range.first);
                    cursor.setPosition(range.second, QTextCursor::KeepAnchor);
                    editor.setTextCursor(cursor);
                    auto once = original;
                    once.replace(range.first, range.second - range.first, "\n");
                    auto twice = once;
                    twice.insert(range.first + 1, '\n');
                    QTest::keyClick(&editor, key, modifier);
                    QCOMPARE(editor.sourceText(), once);
                    QTest::keyClick(&editor, key, modifier);
                    QCOMPARE(editor.sourceText(), twice);
                    editor.undo();
                    QCOMPARE(editor.sourceText(), once);
                    editor.undo();
                    QCOMPARE(editor.sourceText(), original);
                    editor.redo();
                    QCOMPARE(editor.sourceText(), once);
                    editor.redo();
                    QCOMPARE(editor.sourceText(), twice);
                }
            }
        }
    }
    void copySelectionPreservesSourceCharacters_data()
    {
        QTest::addColumn<QString>("selection");
        QTest::newRow("ordinary-newlines") << QStringLiteral("first\r\nsecond\n");
        QTest::newRow("space-and-line-separator") << QStringLiteral("x\u00a0y\u2028z");
        QTest::newRow("mixed-boundaries") << QStringLiteral("\ufdd1A\u00a0\u2028B\u2029\r\nC\n\ufdd0");
    }
    void copySelectionPreservesSourceCharacters()
    {
        QFETCH(QString, selection);
        struct Editor : ReviewCodeEdit {
            using ReviewCodeEdit::createMimeDataFromSelection;
            using ReviewCodeEdit::insertFromMimeData;
        };
        const QString source = "head\r\n" + selection + "tail";
        selection.replace("\r\n", "\n");
        const QString original = "head\n" + selection + "tail";
        for (bool backwards : {false, true}) {
            Editor editor;
            editor.setSourceText(source);
            auto cursor = editor.textCursor();
            const int first = 5; // CRLF occupies one document position.
            const int last = first + static_cast<int>(selection.size());
            cursor.setPosition(backwards ? last : first);
            cursor.setPosition(backwards ? first : last, QTextCursor::KeepAnchor);
            editor.setTextCursor(cursor);
            const std::unique_ptr<QMimeData> mime(editor.createMimeDataFromSelection());
            QVERIFY(mime);
            QCOMPARE(mime->text(), selection);
            QCOMPARE(mime->formats(), QStringList{QStringLiteral("text/plain")});
            editor.moveCursor(QTextCursor::End);
            editor.insertFromMimeData(mime.get());
            QCOMPARE(editor.sourceText(), original + selection);
            editor.undo();
            QCOMPARE(editor.sourceText(), original);
            editor.redo();
            QCOMPARE(editor.sourceText(), original + selection);
        }
    }
    void mixedFrameDelimitersKeepSourceLinesAndHighlighting()
    {
        QTemporaryDir dir;
        auto result = candidate();
        const auto prefix = QStringLiteral("a\ufdd1b\u2029c\ufdd0d\r\n");
        result.files[0].content = prefix + QStringLiteral("x\ufdd0y\ufdd1z\nsame");
        QVERIFY(ProjectScaffolder::create(blueprint(), dir.path()));
        QVERIFY(GenerationService::persistCandidate(dir.path(), "review", result, "fake", "prompt"));
        const auto current = prefix + QStringLiteral("x\ufdd1y\ufdd0z\nsame");
        QVERIFY(write(currentPath(dir.path()), current.toUtf8()));
        CandidateReviewDialog dialog(blueprint(), dir.path(), "review", result);
        for (const char *name : {"currentEditor", "candidateEditor"}) {
            auto *editor = dialog.findChild<ReviewCodeEdit *>(name);
            QVERIFY(editor);
            QList<int> lines;
            for (auto block = editor->document()->begin(); block.isValid(); block = block.next())
                lines.append(editor->lineNumberForBlock(block));
            QCOMPARE(lines, QList<int>({1, 0, 0, 0, 2, 0, 0, 3}));
            QList<int> positions;
            for (const auto &item : editor->extraSelections()) positions.append(item.cursor.position());
            QCOMPARE(positions, QList<int>({8, 10, 12}));
        }
        auto *editor = dialog.findChild<ReviewCodeEdit *>("candidateEditor");
        editor->selectAll();
        editor->insertPlainText("replacement");
        editor->undo();
        auto expected = result.files.first().content;
        QCOMPARE(editor->sourceText(), expected.replace("\r\n", "\n"));
    }
    void diffHighlightsUnicodeDifferences_data()
    {
        QTest::addColumn<QChar>("character");
        QTest::addColumn<QChar>("replacement");
        QTest::newRow("nbsp-versus-space") << QChar(0x00a0) << QChar(' ');
        QTest::newRow("line-separator-versus-newline") << QChar(0x2028) << QChar('\n');
        QTest::newRow("paragraph-separator-versus-newline") << QChar(0x2029) << QChar('\n');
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
