#include "editor_fixture.h"

#include "app/candidate_review_dialog.h"
#include "app/p2g_chat.h"
#include "app/p2g_workbench.h"
#include "generation/workspace_io.h"

#include <QAction>
#include <QComboBox>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTabWidget>
#include <QTextEdit>
#include <QTimer>

namespace {
void answerDraftQuestion(QWidget &owner, QMessageBox::StandardButton answer)
{
    QTimer::singleShot(0, &owner, [answer] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(box);
        auto *button = box->button(answer);
        if (button)
            button->click();
        else
            box->reject();
        QVERIFY(button);
    });
}

QString fileState(const QString &workspace, const QString &node, const QString &path)
{
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr))
        return {};
    return manifest.value("batches").toObject().value("example_" + node).toObject()
        .value("files").toObject().value(path).toObject().value("state").toString();
}
}

class TestP2GIntegration final : public QObject
{
    Q_OBJECT
    QTemporaryDir m_settings;

private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("P2GIntegrationTests");
        QCoreApplication::setApplicationName("Workbench");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }

    void embeddedReviewRoundTrip()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        int clients = 0;
        MainWindow window([&clients](const AiProviderSettings &, QObject *) -> IAiClient * {
            ++clients;
            return nullptr;
        });
        window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        window.resize(1180, 800);
        window.show();
        QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
        window.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY2(compiled.first().first().toBool(), qPrintable(window.v2CompileError()));
        const auto workspace = QFileInfo(window.projectDirectory()).absoluteDir().filePath("workspace");
        const QString computePath = "src/modules/compute/implementation/compute.cpp";
        const QString resultPath = "src/modules/result/implementation/result.cpp";
        const QDir generated(QDir(workspace).filePath("generated-project"));
        auto *workbench = window.findChild<P2GWorkbench *>();
        auto *chat = window.findChild<P2GChat *>();
        auto *compute = window.findChild<QAction *>("reviewExampleComputeAction");
        QVERIFY(workbench && chat && compute);
        QVERIFY(EditorFixture::selectNode(window, 1));
        const auto position = window.v2View()->nodePosition(1);
        workbench->setMode(P2GWorkbench::Mode::Split);
        QTRY_VERIFY(chat->isVisible() && window.v2View()->isVisible());
        auto *input = chat->findChild<QPlainTextEdit *>("p2gChatInput");
        auto *mode = chat->findChild<QComboBox *>("p2gChatMode");
        auto *resume = chat->findChild<QPushButton *>("p2gChatReview");
        QVERIFY(input && mode && resume);
        QVERIFY(!mode->isEnabled() && mode->currentIndex() == 0);
        const QString pending = QStringLiteral("Keep this unsent request");
        input->setPlainText(pending);

        QVERIFY(compute->isEnabled());
        compute->trigger();
        QPointer<CandidateReviewDialog> review = window.findChild<CandidateReviewDialog *>();
        QVERIFY(review && !review->isWindow() && !review->isModal());
        QTRY_VERIFY(review->isVisible() && !chat->isVisible());
        QCOMPARE(review->reviewNodeId(), QStringLiteral("compute"));
        QSignalSpy decisions(review, &CandidateReviewDialog::fileDecisionRecorded);
        auto *accept = review->findChild<QPushButton *>("acceptCandidateButton");
        auto *back = review->findChild<QPushButton *>("backToCanvasButton");
        auto *finish = review->findChild<QPushButton *>("finishReviewButton");
        QVERIFY(accept && back && finish);
        QVERIFY(accept->isEnabled());
        QVERIFY(!QFileInfo::exists(generated.filePath(computePath)));
        accept->click();
        QCOMPARE(decisions.size(), 1);
        QCOMPARE(decisions.first().at(0).toString(), computePath);
        QVERIFY(decisions.first().at(1).toBool());
        QCOMPARE(fileState(workspace, "compute", computePath), QStringLiteral("accepted"));
        const auto accepted = EditorFixture::read(EditorFixture::path("candidates/compute.cpp"));
        QVERIFY(!accepted.isEmpty());
        QCOMPARE(EditorFixture::read(generated.filePath(computePath)), accepted);

        back->click();
        QTRY_VERIFY(review && !review->isVisible() && window.v2View()->isVisible());
        QCOMPARE(workbench->mode(), P2GWorkbench::Mode::Blueprint);
        QCOMPARE(window.v2View()->selectedSourceIndex(), 1);
        QCOMPARE(window.v2View()->nodePosition(1), position);
        window.setTheme(EditorTheme::Theme::Dark);
        workbench->setMode(P2GWorkbench::Mode::Chat);
        QTRY_VERIFY(resume->isVisible() && resume->isEnabled());
        QCOMPARE(input->toPlainText(), pending);
        const auto messages = chat->findChildren<QTextEdit *>("p2gChatMessage");
        QCOMPARE(messages.size(), 1);
        QVERIFY(messages.first()->toPlainText().contains(computePath));
        resume->click();
        QTRY_VERIFY(review && review->isVisible());
        QVERIFY(!accept->isEnabled());
        QCOMPARE(decisions.size(), 1);
        finish->click();
        QTRY_VERIFY(review.isNull());
        QTRY_VERIFY(chat->isVisible() && resume->isVisible() && resume->isEnabled());

        // The next pending module can be opened from chat. A hidden draft still
        // participates in the main window's close guard.
        resume->click();
        review = window.findChild<CandidateReviewDialog *>();
        QVERIFY(review && !review->isWindow());
        QCOMPARE(review->reviewNodeId(), QStringLiteral("result"));
        auto *editor = review->findChild<QPlainTextEdit *>("candidateEditor");
        auto *tabs = review->findChild<QTabWidget *>("reviewViewTabs");
        auto *reject = review->findChild<QPushButton *>("rejectCandidateButton");
        back = review->findChild<QPushButton *>("backToCanvasButton");
        finish = review->findChild<QPushButton *>("finishReviewButton");
        QVERIFY(editor && tabs && reject && back && finish);
        tabs->setCurrentIndex(1);
        const QString draft = QStringLiteral("// keep this review draft\n");
        editor->setPlainText(draft);
        back->click();
        QTRY_VERIFY(!review->isVisible());
        answerDraftQuestion(window, QMessageBox::No);
        QVERIFY(!window.close());
        QTRY_VERIFY(window.isVisible() && review && review->isVisible());
        QCOMPARE(editor->toPlainText(), draft);
        QCOMPARE(fileState(workspace, "result", resultPath), QStringLiteral("pending"));
        answerDraftQuestion(window, QMessageBox::Yes);
        reject->click();
        QCOMPARE(fileState(workspace, "result", resultPath), QStringLiteral("rejected"));
        QVERIFY(!QFileInfo::exists(generated.filePath(resultPath)));
        finish->click();
        QTRY_VERIFY(review.isNull());

        window.setTheme(EditorTheme::Theme::Light);
        workbench->setMode(P2GWorkbench::Mode::Split);
        QTRY_VERIFY(chat->isVisible() && window.v2View()->isVisible());
        QCOMPARE(input->toPlainText(), pending);
        QCOMPARE(chat->findChildren<QTextEdit *>("p2gChatMessage").size(), 2);
        QCOMPARE(window.v2View()->selectedSourceIndex(), 1);
        QCOMPARE(EditorFixture::read(generated.filePath(computePath)), accepted);
        QCOMPARE(clients, 0);
    }
};

QTEST_MAIN(TestP2GIntegration)
#include "tst_p2g_integration.moc"
