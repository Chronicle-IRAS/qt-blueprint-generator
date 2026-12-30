#include "app/p2g_chat.h"
#include "app/p2g_style.h"

#include <QComboBox>
#include <QInputMethodEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTest>
#include <QTextEdit>
#include <QSignalSpy>

namespace {
P2GChat::State editable()
{
    P2GChat::State state;
    state.projectEpoch = 1;
    state.offline = false;
    state.canSuggest = true;
    state.model = QStringLiteral("test-model");
    return state;
}
}

class TestP2GChat final : public QObject
{
    Q_OBJECT

private slots:
    void sendOnlyRequestsAPreview()
    {
        P2GChat chat;
        auto state = editable();
        chat.setState(state);
        auto *input = chat.findChild<QPlainTextEdit *>("p2gChatInput");
        auto *send = chat.findChild<QPushButton *>("p2gChatSend");
        auto *mode = chat.findChild<QComboBox *>("p2gChatMode");
        auto *context = chat.findChild<QLabel *>("p2gChatContext");
        QVERIFY(input && send && mode && context);
        QSignalSpy preview(&chat, &P2GChat::suggestionRequested);
        QSignalSpy generate(&chat, &P2GChat::generationRequested);
        input->setPlainText(QStringLiteral("  \n "));
        QTest::keyClick(input, Qt::Key_Return);
        QVERIFY(!send->isEnabled());
        input->setPlainText(QString(4097, 'a'));
        QVERIFY(!send->isEnabled());
        input->setPlainText(QString(4096, 'a'));
        QVERIFY(send->isEnabled());
        input->setPlainText(QStringLiteral("Counter"));
        input->moveCursor(QTextCursor::End);
        QTest::keyClick(input, Qt::Key_Return, Qt::ShiftModifier);
        input->insertPlainText(QStringLiteral("把步长改为 35"));
        QCOMPARE(input->toPlainText(), QStringLiteral("Counter\n把步长改为 35"));
        QVERIFY(preview.isEmpty());

        QInputMethodEvent composing(QStringLiteral("san"), {});
        QApplication::sendEvent(input, &composing);
        QTest::keyClick(input, Qt::Key_Return);
        QVERIFY(preview.isEmpty());
        QInputMethodEvent committed;
        QApplication::sendEvent(input, &committed);
        input->setPlainText(QStringLiteral("把步长改为 35"));
        const auto beforeSend = chat.promptRevision();
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(chat.promptRevision(), beforeSend);
        QCOMPARE(preview.size(), 1);
        QCOMPARE(preview.first().at(0).toString(), input->toPlainText());
        QCOMPARE(preview.first().at(1).toBool(), false);
        QVERIFY(!chat.findChild<QTextEdit *>("p2gChatMessage"));

        input->insertPlainText("!");
        input->undo();
        QCOMPARE(input->toPlainText(), preview.first().at(0).toString());
        QVERIFY(chat.promptRevision() > beforeSend);
        const auto beforeMode = chat.promptRevision();
        mode->setCurrentIndex(1);
        mode->setCurrentIndex(0);
        QVERIFY(chat.promptRevision() > beforeMode);
        chat.restorePrompt(QStringLiteral("Keep the initial value"), true);
        QCOMPARE(mode->currentIndex(), 1);
        QCOMPARE(context->accessibleName(), state.model);
        send->click();
        QCOMPARE(preview.size(), 2);
        QCOMPARE(preview.last().at(0).toString(), QStringLiteral("Keep the initial value"));
        QCOMPARE(preview.last().at(1).toBool(), true);
        state.offline = true;
        chat.setState(state);
        QVERIFY(!mode->isEnabled());
        QCOMPARE(mode->currentIndex(), 0);
        state.canSuggest = false;
        chat.setState(state);
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(preview.size(), 2);
        QVERIFY(generate.isEmpty());
    }

    void projectSwitchClearsTranscriptAndUndo()
    {
        P2GChat chat;
        auto state = editable();
        chat.setState(state);
        auto *input = chat.findChild<QPlainTextEdit *>("p2gChatInput");
        auto *mode = chat.findChild<QComboBox *>("p2gChatMode");
        QVERIFY(input && mode);
        chat.recordDraft(QStringLiteral("Counter"), QStringLiteral("Initial 8, step 20"));
        chat.restorePrompt(QStringLiteral("Step 35"), false);
        chat.recordSuggestion(input->toPlainText(), QStringLiteral("20 → 35"), false);
        QVERIFY(input->toPlainText().isEmpty());
        chat.restorePrompt(QStringLiteral("Pending change"), true);
        chat.recordSuggestion(QStringLiteral("Menu action"), QStringLiteral("35 → 40"), false, false);
        chat.recordReview("counter", "src/counter.cpp", true);
        chat.recordReview("page", "src/page.cpp", false);
        chat.hide();
        chat.setState(state);
        chat.show();
        QCOMPARE(chat.findChildren<QTextEdit *>("p2gChatBubble").size(), 3);
        const auto messages = chat.findChildren<QTextEdit *>("p2gChatMessage");
        QCOMPARE(messages.size(), 5);
        QVERIFY(messages[1]->toPlainText().contains(QStringLiteral("20 → 35")));
        QVERIFY(messages[3]->toPlainText().contains(QStringLiteral("src/counter.cpp")));
        QVERIFY(messages[4]->toPlainText().contains(QStringLiteral("src/page.cpp")));
        QCOMPARE(input->toPlainText(), QStringLiteral("Pending change"));
        QCOMPARE(mode->currentIndex(), 1);
        input->insertPlainText(QStringLiteral("!"));

        ++state.projectEpoch;
        chat.setState(state);
        input->undo();
        QVERIFY(input->toPlainText().isEmpty());
        QCOMPARE(mode->currentIndex(), 0);
        QVERIFY(!chat.findChild<QTextEdit *>("p2gChatMessage"));
        QVERIFY(!chat.findChild<QTextEdit *>("p2gChatBubble"));
    }

    void actionsReflectTheActualOperation()
    {
        P2GChat chat;
        auto state = editable();
        auto *check = chat.findChild<QPushButton *>("p2gChatCheck");
        auto *generate = chat.findChild<QPushButton *>("p2gChatGenerate");
        auto *cancel = chat.findChild<QPushButton *>("p2gChatCancel");
        auto *retry = chat.findChild<QPushButton *>("p2gChatRetry");
        auto *review = chat.findChild<QPushButton *>("p2gChatReview");
        QVERIFY(check && generate && cancel && retry && review);
        QSignalSpy checked(&chat, &P2GChat::checkRequested);
        QSignalSpy generated(&chat, &P2GChat::generationRequested);
        QSignalSpy cancelled(&chat, &P2GChat::cancelRequested);
        QSignalSpy retried(&chat, &P2GChat::retryRequested);
        QSignalSpy reviewed(&chat, &P2GChat::reviewRequested);

        state.modified = state.canCheck = true;
        chat.setState(state);
        QVERIFY(generate->isHidden());
        check->click();
        QCOMPARE(checked.size(), 1);
        QVERIFY(generated.isEmpty());
        state.modified = false;
        state.canGenerate = true;
        chat.setState(state);
        generate->click();
        QCOMPARE(generated.size(), 1);
        state.canCancel = true;
        chat.setState(state);
        QVERIFY(generate->isHidden());
        cancel->click();
        QCOMPARE(cancelled.size(), 1);
        state.canCancel = false;
        state.retryNode = "failed-module";
        state.generateNode = "new-selection";
        state.reviewNode = "pending-module";
        chat.setState(state);
        QVERIFY(retry->toolTip().contains(state.retryNode));
        QVERIFY(!retry->toolTip().contains(state.generateNode));
        QVERIFY(review->toolTip().contains(state.reviewNode));
        retry->click();
        review->click();
        QCOMPARE(retried.size(), 1);
        QCOMPARE(reviewed.size(), 1);
        QCOMPARE(generated.size(), 1);
    }

    void narrowLayout()
    {
        P2GChat chat;
        chat.setStyleSheet(P2GStyle::styleSheet(chat.palette()));
        auto state = editable();
        state.canGenerate = true;
        state.retryNode = "retry";
        state.reviewNode = "review";
        state.status = QString(350, 'z');
        chat.setState(state);
        chat.resize(260, 200);
        chat.show();
        const QString text = QStringLiteral("<img src='remote'>\n") + QString(400, 'x');
        chat.recordSuggestion(text, text, true);
        auto *send = chat.findChild<QPushButton *>("p2gChatSend");
        auto *bubble = chat.findChild<QTextEdit *>("p2gChatBubble");
        auto *history = chat.findChild<QScrollArea *>("p2gChatHistory");
        QVERIFY(send && bubble && history);
        QTRY_VERIFY(history->verticalScrollBar()->maximum() > 0);
        QCOMPARE(bubble->toPlainText(), text);
        QTRY_VERIFY(bubble->height() > bubble->fontMetrics().height() * 3);
        QTRY_COMPARE(bubble->verticalScrollBar()->maximum(), 0);
        QTRY_COMPARE(history->verticalScrollBar()->value(), history->verticalScrollBar()->maximum());
        QVERIFY(chat.minimumSizeHint().width() <= 260);
        QVERIFY(chat.minimumSizeHint().height() <= 200);
        QVERIFY(chat.rect().contains(send->mapTo(&chat, send->rect().bottomRight())));
        QVERIFY(history->viewport()->height() > 0);
    }
};

QTEST_MAIN(TestP2GChat)
#include "tst_p2g_chat.moc"
