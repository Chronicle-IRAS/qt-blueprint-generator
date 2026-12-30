#include "app/generation_controller.h"
#include "app/generation_progress_widget.h"
#include "ai/fake_ai_client.h"
#include "ui/theme.h"

#include <QApplication>
#include <QFile>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

namespace {
BlueprintDocument document()
{
    BlueprintDocument d;
    d.projectId = "project";
    d.projectName = "Demo";
    d.target = "qt6-widgets-cpp17-cmake";
    for (auto p : {qMakePair("start", NodeType::Start), qMakePair("logic", NodeType::LogicModule),
                   qMakePair("end", NodeType::End)}) {
        BlueprintNode n;
        n.id = p.first;
        n.type = p.second;
        n.name = p.first + QStringLiteral(" node");
        n.description = "Complete contract";
        d.nodes.append(n);
    }
    d.edges = {{"a", "start", "logic", {}}, {"b", "logic", "end", {}}};
    return d;
}

QByteArray goodResponse()
{
    return R"({"nodeId":"logic","summary":"done","files":[{"path":"src/modules/logic/implementation/worker.cpp","content":"// candidate"}]})";
}

class ManualClient final : public IAiClient
{
public:
    using IAiClient::IAiClient;
    int requests = 0;
    QUuid current;
    void generate(const AiRequest &request) override { current = request.requestId; ++requests; }
    void reply(const QByteArray &bytes = goodResponse())
    {
        emit responseReady(QUuid::createUuid(), bytes);
    }
    void replyTo(const QUuid &id, const QByteArray &bytes = goodResponse())
    {
        emit responseReady(id, bytes);
    }
    void fail(const QUuid &id, AiErrorKind kind = AiErrorKind::Timeout)
    {
        emit requestFailed(id, AiClientError{kind, 500, "secret provider body"});
    }
};

QString labelText(const GenerationProgressWidget &widget, const char *name)
{
    auto *label = widget.findChild<QLabel *>(QString::fromLatin1(name));
    return label ? label->text() : QString();
}

bool labelShown(const GenerationProgressWidget &widget, const char *name)
{
    auto *label = widget.findChild<QLabel *>(QString::fromLatin1(name));
    return label && !label->isHidden();
}
}

class GenerationProgressTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light); }
    void cleanup() { EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light); }

    void phaseLabelsAndElapsedFormatting()
    {
        using Phase = GenerationController::Phase;
        for (auto phase : {Phase::Idle, Phase::Preparing, Phase::Composing, Phase::Waiting,
                           Phase::Parsing, Phase::Validating, Phase::Reviewing, Phase::Accepted,
                           Phase::Rejected, Phase::Cancelled, Phase::Failed, Phase::Completed}) {
            QVERIFY(!GenerationProgressWidget::phaseLabel(phase).isEmpty());
        }
        QCOMPARE(GenerationProgressWidget::phaseLabel(Phase::Reviewing),
                 GenerationProgressWidget::tr("Awaiting review"));
        QCOMPARE(GenerationProgressWidget::formatElapsed(0), QStringLiteral("0s"));
        QCOMPARE(GenerationProgressWidget::formatElapsed(9999), QStringLiteral("9s"));
        QCOMPARE(GenerationProgressWidget::formatElapsed(10000), QStringLiteral("10s"));
        QCOMPARE(GenerationProgressWidget::formatElapsed(30000), QStringLiteral("30s"));
        QCOMPARE(GenerationProgressWidget::formatElapsed(60000), QStringLiteral("1m 00s"));
        QCOMPARE(GenerationProgressWidget::formatElapsed(61000), QStringLiteral("1m 01s"));
    }

    void fastAndSlowWaitTiers()
    {
        GenerationProgressWidget widget;
        widget.show();
        qint64 now = 0;
        widget.setClock([&now] { return now; });

        GenerationProgressState state;
        state.projectName = "Demo";
        state.nodeId = "logic";
        state.nodeName = "logic node";
        state.modelName = "saved-model";
        state.providerOrigin = "api.example.invalid";
        state.completedCount = 1;
        state.totalCount = 3;
        state.pendingReviewCount = 2;
        state.phase = GenerationController::Phase::Waiting;
        state.requestDispatched = true;
        state.canCancel = true;
        widget.setState(state);

        QVERIFY(labelText(widget, "generationProgressContextLabel").contains("Demo"));
        QVERIFY(labelText(widget, "generationProgressContextLabel").contains("logic node"));
        QVERIFY(labelText(widget, "generationProgressContextLabel").contains("logic"));
        QVERIFY(labelText(widget, "generationProgressContextLabel").contains("saved-model @ api.example.invalid"));
        QCOMPARE(labelText(widget, "generationProgressCountLabel"), widget.tr("Completed 1/3"));
        QCOMPARE(labelText(widget, "generationProgressPendingLabel"), widget.tr("Pending review: 2"));
        auto *bar = widget.findChild<QProgressBar *>("generationProgressBusyBar");
        QVERIFY(bar);
        QCOMPARE(bar->minimum(), 0);
        QCOMPARE(bar->maximum(), 0); // indeterminate while a real request is in flight
        QVERIFY(!bar->isTextVisible());

        // Fast reply: below 10s stays on the plain waiting hint.
        now = 5000;
        widget.tickElapsed();
        QCOMPARE(widget.longWaitTier(), 0);
        QCOMPARE(widget.elapsedMs(), 5000);
        QVERIFY(labelText(widget, "generationProgressElapsedLabel").contains("5s"));
        QVERIFY(labelText(widget, "generationProgressWaitHint").contains("Waiting for model response"));

        // 10s tier.
        now = 10000;
        widget.tickElapsed();
        QCOMPARE(widget.longWaitTier(), 1);
        QVERIFY(labelText(widget, "generationProgressWaitHint").contains("10s"));
        QVERIFY(!labelText(widget, "generationProgressWaitHint").contains("30s"));

        // 30s tier.
        now = 30000;
        widget.tickElapsed();
        QCOMPARE(widget.longWaitTier(), 2);
        QVERIFY(labelText(widget, "generationProgressWaitHint").contains("30s"));
        QVERIFY(labelText(widget, "generationProgressElapsedLabel").contains("30s"));
        QVERIFY(labelShown(widget, "generationProgressBillingNotice"));
        QVERIFY(labelText(widget, "generationProgressBillingNotice").contains("charges"));
        // Still indeterminate: never a fake percentage.
        QCOMPARE(bar->maximum(), 0);
    }

    void transferTraceUsesOnlyObservedEvents()
    {
        using Transfer = IAiClient::Transfer;
        using Phase = GenerationController::Phase;
        GenerationProgressWidget widget;
        qint64 now = 0;
        widget.setClock([&now] { return now; });
        GenerationProgressState state;
        state.nodeId = "logic";
        state.phase = Phase::Preparing;
        widget.setState(state);
        now = 200;
        state.phase = Phase::Composing;
        widget.setState(state);
        now = 400;
        state.phase = Phase::Waiting;
        widget.setState(state);
        QCOMPARE(widget.elapsedMs(), 400);
        widget.setTransferProgress(Transfer::Started, 0);
        QVERIFY(!labelShown(widget, "generationProgressWaitHint"));
        now = 15000;
        widget.tickElapsed();
        QCOMPARE(widget.longWaitTier(), 0);
        widget.setTransferProgress(Transfer::Sent, 0);
        QVERIFY(labelText(widget, "generationProgressWaitHint").contains("Request sent"));
        now = 46000;
        widget.tickElapsed();
        QCOMPARE(widget.longWaitTier(), 2);
        const auto steps = [&] { return labelText(widget, "generationProgressSteps"); };
        QVERIFY(steps().contains("31s"));
        QVERIFY(!steps().contains("TLS"));
        QVERIFY(steps().contains("Composing prompt"));
        widget.setTransferProgress(Transfer::Receiving, 3);
        widget.setTransferProgress(Transfer::Receiving, 456);
        widget.setTransferProgress(Transfer::Sent, 0); // late upload notification
        widget.tickElapsed();
        QCOMPARE(labelText(widget, "generationProgressPhaseBadge"), QStringLiteral("Receiving response"));
        QVERIFY(steps().contains("456 bytes"));
        QVERIFY(!labelShown(widget, "generationProgressWaitHint"));
        widget.setTransferProgress(Transfer::Received, 789);
        state.phase = Phase::Parsing;
        widget.setState(state);
        state.phase = Phase::Validating;
        widget.setState(state);
        state.phase = Phase::Reviewing;
        widget.setState(state);
        QVERIFY(steps().contains("789 bytes"));
        QVERIFY(steps().contains("Request sent"));
        QVERIFY(steps().contains("Waiting for model"));
        QVERIFY(steps().contains("Receiving response"));
        QVERIFY(steps().contains("Code generated"));
        QVERIFY(steps().contains("Parsing and checking code"));
        QVERIFY(steps().contains("Preparing candidate files"));
        state.phase = Phase::Preparing;
        widget.setState(state);
        QVERIFY(steps().isEmpty());
    }

    void failedResponseDoesNotClaimCodeOrLeakIntoAnotherModule()
    {
        using Phase = GenerationController::Phase;
        GenerationProgressWidget widget;
        qint64 now = 0;
        widget.setClock([&now] { return now; });
        GenerationProgressState state;
        state.nodeId = "logic";
        state.phase = Phase::Waiting;
        state.requestDispatched = true;
        widget.setState(state);
        now = 12000;
        state.phase = Phase::Parsing;
        widget.setState(state);
        state.phase = Phase::Failed;
        state.canRetry = true;
        widget.setState(state);
        const auto trace = labelText(widget, "generationProgressSteps");
        QVERIFY(trace.contains("Waiting for model"));
        QVERIFY(trace.contains("Parsing and checking code"));
        QVERIFY(!trace.contains("Request sent"));
        QVERIFY(!trace.contains("Code generated"));
        QCOMPARE(widget.elapsedMs(), 12000);
        auto *retry = widget.findChild<QPushButton *>("generationProgressRetryButton");
        QVERIFY(retry && retry->toolTip().contains("logic"));

        state.nodeId = "display";
        state.phase = Phase::Reviewing;
        state.requestDispatched = false;
        state.canRetry = false;
        state.fromCache = true;
        widget.setState(state);
        QCOMPARE(widget.elapsedMs(), 0);
        QVERIFY(!labelShown(widget, "generationProgressSteps"));
        QVERIFY(!retry->toolTip().contains("logic"));
        QVERIFY(labelText(widget, "generationProgressWaitHint").contains("no provider request"));
    }

    void phasesDriveBusyBarAndActions()
    {
        using Phase = GenerationController::Phase;
        GenerationProgressWidget widget;
        widget.show();

        GenerationProgressState state;
        state.totalCount = 4;
        state.completedCount = 2;
        state.pendingReviewCount = 1;
        auto *bar = widget.findChild<QProgressBar *>("generationProgressBusyBar");
        QVERIFY(bar);

        for (auto phase : {Phase::Preparing, Phase::Composing, Phase::Waiting, Phase::Parsing, Phase::Validating}) {
            state.phase = phase;
            widget.setState(state);
            QCOMPARE(bar->minimum(), 0);
            QCOMPARE(bar->maximum(), 0);
        }
        for (auto phase : {Phase::Reviewing, Phase::Accepted, Phase::Rejected, Phase::Cancelled,
                           Phase::Failed, Phase::Completed}) {
            state.phase = phase;
            widget.setState(state);
            QCOMPARE(bar->minimum(), 0);
            QCOMPARE(bar->maximum(), 4);
            QCOMPARE(bar->value(), 2);
            QVERIFY(bar->isVisible());
        }
        state.phase = Phase::Idle;
        state.totalCount = 0;
        state.completedCount = 0;
        widget.setState(state);
        QVERIFY(!labelShown(widget, "generationProgressCountLabel")); // total unknown/zero in idle representation
        QVERIFY(!bar->isVisible());
        QVERIFY(!labelShown(widget, "generationProgressPendingLabel"));

        // Unknown total hides the counter instead of inventing one.
        state.phase = Phase::Reviewing;
        state.totalCount = 0;
        state.completedCount = 0;
        widget.setState(state);
        QVERIFY(!labelShown(widget, "generationProgressCountLabel"));

        // Action visibility and signals.
        state.totalCount = 1;
        state.phase = Phase::Waiting;
        state.canCancel = true;
        state.canStopFollowing = true;
        state.canRetry = true;
        state.canResumeReview = true;
        state.canDismiss = true;
        widget.setState(state);
        const QList<QPair<const char *, void (GenerationProgressWidget::*)()>> actions{
            {"generationProgressCancelButton", &GenerationProgressWidget::cancelRequested},
            {"generationProgressStopFollowingButton", &GenerationProgressWidget::stopFollowingRequested},
            {"generationProgressRetryButton", &GenerationProgressWidget::retryRequested},
            {"generationProgressResumeReviewButton", &GenerationProgressWidget::resumeReviewRequested},
            {"generationProgressDismissButton", &GenerationProgressWidget::dismissRequested}};
        for (const auto &action : actions) {
            auto *button = widget.findChild<QPushButton *>(QString::fromLatin1(action.first));
            QVERIFY(button);
            QVERIFY2(!button->isHidden(), action.first);
            QVERIFY(button->isEnabled());
            QSignalSpy spy(&widget, action.second);
            button->click();
            QCOMPARE(spy.size(), 1);
        }
        state.canCancel = state.canStopFollowing = state.canRetry = state.canResumeReview = state.canDismiss = false;
        widget.setState(state);
        for (const auto &action : actions) {
            auto *button = widget.findChild<QPushButton *>(QString::fromLatin1(action.first));
            QVERIFY(button && button->isHidden());
        }
    }

    void cancelBillingNoticeAndFrozenElapsed()
    {
        GenerationProgressWidget widget;
        widget.show();
        qint64 now = 0;
        widget.setClock([&now] { return now; });

        GenerationProgressState state;
        state.nodeId = "logic";
        state.totalCount = 2;
        state.completedCount = 1;
        state.phase = GenerationController::Phase::Waiting;
        state.requestDispatched = true;
        state.canCancel = true;
        widget.setState(state);
        QVERIFY(labelText(widget, "generationProgressBillingNotice").contains("charges"));
        now = 12000;
        widget.tickElapsed();
        QVERIFY(labelText(widget, "generationProgressElapsedLabel").contains("12s"));

        // Cancelled after dispatch keeps the frozen wait time and the charge warning.
        state.phase = GenerationController::Phase::Cancelled;
        state.canCancel = false;
        state.canRetry = true;
        state.detailMessage = "Generation cancelled.";
        widget.setState(state);
        QCOMPARE(widget.elapsedMs(), 12000);
        QVERIFY(labelText(widget, "generationProgressElapsedLabel").contains("12s"));
        QVERIFY(labelShown(widget, "generationProgressBillingNotice"));
        QVERIFY(labelText(widget, "generationProgressBillingNotice").contains("charges"));
        QVERIFY(!labelShown(widget, "generationProgressWaitHint"));
        auto *cancel = widget.findChild<QPushButton *>("generationProgressCancelButton");
        auto *retry = widget.findChild<QPushButton *>("generationProgressRetryButton");
        QVERIFY(cancel && cancel->isHidden());
        QVERIFY(retry && !retry->isHidden());
        QCOMPARE(labelText(widget, "generationProgressDetailLabel"), QStringLiteral("Generation cancelled."));

        // A cancel before dispatch must not show a charge warning.
        state.phase = GenerationController::Phase::Cancelled;
        state.requestDispatched = false;
        widget.setState(state);
        QVERIFY(!labelShown(widget, "generationProgressBillingNotice"));
    }

    void sameNodePreflightFailureDropsPreviousTransfer()
    {
        using Phase = GenerationController::Phase;
        GenerationProgressWidget widget;
        qint64 now = 0;
        widget.setClock([&now] { return now; });
        GenerationProgressState state;
        state.nodeId = "logic";
        state.phase = Phase::Waiting;
        state.requestDispatched = true;
        widget.setState(state);
        widget.setTransferProgress(IAiClient::Transfer::Sent, 0);
        now = 3000;
        state.phase = Phase::Cancelled;
        widget.setState(state);
        QCOMPARE(widget.elapsedMs(), 3000);
        QVERIFY(labelText(widget, "generationProgressSteps").contains("Request sent"));
        QVERIFY(labelShown(widget, "generationProgressBillingNotice"));

        // A second attempt for the same module can fail before entering Preparing.
        state.phase = Phase::Failed;
        state.requestDispatched = false;
        widget.setState(state);
        QCOMPARE(widget.elapsedMs(), 0);
        QVERIFY(labelText(widget, "generationProgressSteps").isEmpty());
        QVERIFY(!labelShown(widget, "generationProgressBillingNotice"));
        QVERIFY(!labelShown(widget, "generationProgressWaitHint"));
    }

    void secretFreeRendering()
    {
        const QString key = QStringLiteral("sk-proj-abcdef1234567890");
        const QString url = QStringLiteral("https://user:pass@api.example.invalid/v1");
        const QString bearer = QStringLiteral("Bearer abc.def.ghi123");
        const QString kv = QStringLiteral("api_key=super-secret-value");
        QVERIFY(!GenerationController::sanitizeSafeText(key).contains("abcdef1234567890"));
        QVERIFY(GenerationController::sanitizeSafeText(key).contains("[REDACTED]"));
        QVERIFY(!GenerationController::sanitizeSafeText(url).contains("user:pass"));
        QVERIFY(GenerationController::sanitizeSafeText(url).contains("https://[REDACTED]@api.example.invalid/v1"));
        QVERIFY(!GenerationController::sanitizeSafeText(bearer).contains("abc.def.ghi123"));
        QVERIFY(!GenerationController::sanitizeSafeText(kv).contains("super-secret-value"));
        QVERIFY(!GenerationController::sanitizeSafeText("Authorization: Bearer xyz").contains("Bearer xyz"));

        GenerationProgressWidget widget;
        widget.show();
        GenerationProgressState state;
        state.projectName = "Demo " + key;
        state.nodeId = "logic";
        state.nodeName = "node " + kv;
        state.modelName = "model " + bearer;
        state.providerOrigin = url;
        state.totalCount = 1;
        state.phase = GenerationController::Phase::Failed;
        state.detailMessage = "provider said " + key + " " + bearer + " " + kv + " " + url;
        widget.setState(state);
        for (const char *name : {"generationProgressContextLabel", "generationProgressDetailLabel"}) {
            const QString text = labelText(widget, name);
            QVERIFY(!text.contains("abcdef1234567890"));
            QVERIFY(!text.contains("user:pass"));
            QVERIFY(!text.contains("abc.def.ghi123"));
            QVERIFY(!text.contains("super-secret-value"));
            QVERIFY(text.contains("[REDACTED]"));
        }
        auto *detail = widget.findChild<QLabel *>("generationProgressDetailLabel");
        QVERIFY(detail && detail->textFormat() == Qt::PlainText);
    }

    void themeSwitchUpdatesStylesheet()
    {
        GenerationProgressWidget widget;
        widget.show();
        GenerationProgressState state;
        state.totalCount = 1;
        state.phase = GenerationController::Phase::Waiting;
        widget.setState(state);

        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light);
        widget.refreshTheme();
        const QString light = widget.styleSheet();
        QVERIFY(light.contains(EditorTheme::colors(EditorTheme::Theme::Light).surface.name()));

        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Dark);
        widget.refreshTheme();
        const QString dark = widget.styleSheet();
        QVERIFY(dark.contains(EditorTheme::colors(EditorTheme::Theme::Dark).surface.name()));
        QVERIFY(light != dark);

        // Phase badges differ between failure and completion in the same theme.
        state.phase = GenerationController::Phase::Failed;
        widget.setState(state);
        const QString failed = widget.styleSheet();
        state.phase = GenerationController::Phase::Completed;
        widget.setState(state);
        const QString completed = widget.styleSheet();
        QVERIFY(failed != completed);
        QVERIFY(completed.contains(EditorTheme::colors(EditorTheme::Theme::Dark).diffAdded.name()));
    }

    void reusedReviewHintAndClockResetAcrossNodes()
    {
        using Phase = GenerationController::Phase;
        GenerationProgressWidget widget;
        widget.show();
        qint64 now = 0;
        widget.setClock([&now] { return now; });

        GenerationProgressState state;
        state.nodeId = "logic";
        state.nodeName = "logic node";
        state.totalCount = 2;
        state.completedCount = 0;
        state.phase = Phase::Waiting;
        state.requestDispatched = true;
        widget.setState(state);
        now = 5000;
        widget.tickElapsed();
        QCOMPARE(widget.elapsedMs(), 5000);

        // Next node in a multi-node plan starts from zero.
        state.nodeId = "other";
        state.nodeName = "other node";
        state.phase = Phase::Preparing;
        state.requestDispatched = false;
        widget.setState(state);
        QCOMPARE(widget.elapsedMs(), 0);
        state.phase = Phase::Composing;
        widget.setState(state);
        state.phase = Phase::Waiting;
        widget.setState(state);
        now = 7000;
        widget.tickElapsed();
        QCOMPARE(widget.elapsedMs(), 2000);

        // Reusing an existing review record: frozen elapsed, no charge notice, cached label.
        state.phase = Phase::Reviewing;
        state.completedCount = 1;
        state.pendingReviewCount = 1;
        state.fromCache = true;
        state.requestDispatched = false;
        state.canResumeReview = true;
        widget.setState(state);
        QCOMPARE(widget.elapsedMs(), 2000);
        QVERIFY(labelText(widget, "generationProgressWaitHint").contains("Reused existing review record"));
        QVERIFY(labelText(widget, "generationProgressWaitHint").contains("no provider request"));
        QVERIFY(labelText(widget, "generationProgressContextLabel").contains("Cached"));
        QVERIFY(!labelShown(widget, "generationProgressBillingNotice"));
        QCOMPARE(labelText(widget, "generationProgressCountLabel"), widget.tr("Completed 1/2"));
        auto *resume = widget.findChild<QPushButton *>("generationProgressResumeReviewButton");
        QVERIFY(resume && !resume->isHidden() && resume->isEnabled());
    }

    void controllerEmitsRealPhases()
    {
        using Phase = GenerationController::Phase;
        {
            ManualClient *client = nullptr;
            GenerationController c([&](const AiProviderSettings &, QObject *parent) {
                client = new ManualClient(parent);
                return client;
            });
            QStringList phases;
            QList<GenerationController::State> states;
            bool dispatchedInWaiting = false;
            connect(&c, &GenerationController::phaseChanged, this, [&](Phase phase, const QString &, const QString &) {
                phases.append(QString::number(int(phase)));
                if (phase == Phase::Waiting)
                    dispatchedInWaiting = c.wasRequestDispatched();
            });
            connect(&c, &GenerationController::stateChanged, this, [&](GenerationController::State s) {
                states.append(s);
            });
            QTemporaryDir dir;
            QVERIFY(c.start(document(), "logic", dir.path(), {}));
            QVERIFY(client && client->requests == 1);
            QVERIFY(dispatchedInWaiting);
            QVERIFY(c.wasRequestDispatched());
            QSignalSpy transfers(&c, &GenerationController::transferProgress);
            emit client->transferProgress(QUuid::createUuid(), IAiClient::Transfer::Receiving, 12);
            client->reply(); // wrong request ID
            QCOMPARE(c.phase(), Phase::Waiting);
            QCOMPARE(transfers.count(), 0);
            emit client->transferProgress(client->current, IAiClient::Transfer::Sent, 0);
            QCOMPARE(transfers.count(), 1);
            c.cancel();
            emit client->transferProgress(client->current, IAiClient::Transfer::Received, 54);
            client->replyTo(client->current);
            QCOMPARE(transfers.count(), 1);
            QCOMPARE(client->requests, 1);
            QCOMPARE(c.state(), GenerationController::State::Cancelled);
            const QList<int> expected{int(Phase::Preparing), int(Phase::Composing), int(Phase::Waiting),
                                      int(Phase::Cancelled)};
            QStringList expectedStrings;
            for (int p : expected) expectedStrings.append(QString::number(p));
            QCOMPARE(phases, expectedStrings);
            QVERIFY(states.contains(GenerationController::State::Generating));
            QCOMPARE(states.constLast(), GenerationController::State::Cancelled);
        }
        {
            // Synchronous success: real phase order through parsing, validation and review.
            GenerationController c([](const AiProviderSettings &, QObject *parent) {
                auto *fake = new FakeAiClient(parent);
                fake->setSuccessfulResponse(goodResponse());
                return fake;
            });
            QStringList phases;
                connect(&c, &GenerationController::phaseChanged, this, [&](Phase phase, const QString &node, const QString &model) {
                phases.append(QString::number(int(phase)));
                if (phase == Phase::Waiting) {
                    QCOMPARE(node, QStringLiteral("logic"));
                    QVERIFY(!model.isEmpty());
                }
            });
            QTemporaryDir dir;
            QVERIFY(c.start(document(), "logic", dir.path(), {}));
            QTRY_COMPARE(c.state(), GenerationController::State::Success);
            const QList<int> expected{int(Phase::Preparing), int(Phase::Composing), int(Phase::Waiting),
                                      int(Phase::Parsing), int(Phase::Validating), int(Phase::Reviewing)};
            QStringList expectedStrings;
            for (int p : expected) expectedStrings.append(QString::number(p));
            QCOMPARE(phases, expectedStrings);
            QVERIFY(c.wasRequestDispatched());
        }
        {
            // Preflight failure never claims preparing/dispatch.
            GenerationController c([&](const AiProviderSettings &, QObject *parent) {
                return new FakeAiClient(parent);
            });
            QStringList phases;
            connect(&c, &GenerationController::phaseChanged, this, [&](Phase phase, const QString &, const QString &) {
                phases.append(QString::number(int(phase)));
            });
            QTemporaryDir dir;
            QVERIFY(!c.start(document(), "missing", dir.path(), {}));
            QCOMPARE(phases, QStringList{QString::number(int(Phase::Failed))});
            QVERIFY(!c.wasRequestDispatched());
            QCOMPARE(c.state(), GenerationController::State::Failed);
        }
        {
            // Provider exception: safe message, no secret, phase Failed after dispatch.
            GenerationController c([](const AiProviderSettings &, QObject *parent) {
                auto *fake = new FakeAiClient(parent);
                fake->setFailure({AiErrorKind::Timeout, 504, "secret provider body"});
                return fake;
            });
            QStringList phases;
            connect(&c, &GenerationController::phaseChanged, this, [&](Phase phase, const QString &, const QString &) {
                phases.append(QString::number(int(phase)));
            });
            QTemporaryDir dir;
            QVERIFY(c.start(document(), "logic", dir.path(), {}));
            QTRY_COMPARE(c.state(), GenerationController::State::Failed);
            QVERIFY(phases.contains(QString::number(int(Phase::Waiting))));
            QCOMPARE(phases.constLast(), QString::number(int(Phase::Failed)));
            QVERIFY(!c.errorMessage().contains("secret"));
            QVERIFY(c.errorMessage().contains("timed out", Qt::CaseInsensitive));
            QVERIFY(c.wasRequestDispatched());
        }
    }
};

QTEST_MAIN(GenerationProgressTest)
#include "tst_generation_progress.moc"
