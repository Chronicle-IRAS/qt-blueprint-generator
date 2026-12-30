#include "app/generation_progress_widget.h"

#include "ui/theme.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QtGlobal>
#include <utility>

GenerationProgressWidget::GenerationProgressWidget(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("generationProgressWidget"));
    setFrameShape(QFrame::NoFrame);
    m_defaultClock.start();

    m_elapsedTimer = new QTimer(this);
    m_elapsedTimer->setInterval(250);
    connect(m_elapsedTimer, &QTimer::timeout, this, &GenerationProgressWidget::tickElapsed);

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(10, 6, 10, 6);
    rootLayout->setSpacing(4);

    // Keep the task identity legible when several actions are available
    // together, including after cancellation in a narrow workbench.
    auto *headerRow = new QHBoxLayout;
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(8);

    const auto makeLabel = [this](const QString &name) {
        auto *label = new QLabel(this);
        label->setObjectName(name);
        label->setTextFormat(Qt::PlainText);
        return label;
    };

    m_phaseBadge = makeLabel(QStringLiteral("generationProgressPhaseBadge"));
    m_phaseBadge->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    m_contextLabel = makeLabel(QStringLiteral("generationProgressContextLabel"));
    m_contextLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_contextLabel->setMinimumWidth(1);
    m_contextLabel->setWordWrap(true);

    m_countLabel = makeLabel(QStringLiteral("generationProgressCountLabel"));
    m_pendingLabel = makeLabel(QStringLiteral("generationProgressPendingLabel"));
    m_elapsedLabel = makeLabel(QStringLiteral("generationProgressElapsedLabel"));

    m_resumeReviewButton = new QPushButton(this);
    m_resumeReviewButton->setObjectName(QStringLiteral("generationProgressResumeReviewButton"));
    connect(m_resumeReviewButton, &QPushButton::clicked, this, &GenerationProgressWidget::resumeReviewRequested);

    m_retryButton = new QPushButton(this);
    m_retryButton->setObjectName(QStringLiteral("generationProgressRetryButton"));
    m_retryButton->setProperty("role", "primary");
    connect(m_retryButton, &QPushButton::clicked, this, &GenerationProgressWidget::retryRequested);

    m_stopFollowingButton = new QPushButton(this);
    m_stopFollowingButton->setObjectName(QStringLiteral("generationProgressStopFollowingButton"));
    connect(m_stopFollowingButton, &QPushButton::clicked, this, &GenerationProgressWidget::stopFollowingRequested);

    m_cancelButton = new QPushButton(this);
    m_cancelButton->setObjectName(QStringLiteral("generationProgressCancelButton"));
    m_cancelButton->setProperty("role", "danger");
    connect(m_cancelButton, &QPushButton::clicked, this, &GenerationProgressWidget::cancelRequested);

    m_dismissButton = new QPushButton(this);
    m_dismissButton->setObjectName(QStringLiteral("generationProgressDismissButton"));
    m_dismissButton->setProperty("role", "quiet");
    connect(m_dismissButton, &QPushButton::clicked, this, &GenerationProgressWidget::dismissRequested);

    headerRow->addWidget(m_phaseBadge);
    headerRow->addWidget(m_contextLabel, 1);
    headerRow->addWidget(m_elapsedLabel);
    rootLayout->addLayout(headerRow);

    auto *controls = new QHBoxLayout;
    controls->setSpacing(8);
    m_countLabel->setWordWrap(true);
    m_pendingLabel->setWordWrap(true);
    controls->addWidget(m_countLabel);
    controls->addWidget(m_pendingLabel);
    controls->addStretch();
    controls->addWidget(m_resumeReviewButton);
    controls->addWidget(m_retryButton);
    controls->addWidget(m_stopFollowingButton);
    controls->addWidget(m_cancelButton);
    controls->addWidget(m_dismissButton);
    rootLayout->addLayout(controls);

    // Lightweight progress bar: indeterminate only during real in-flight phases,
    // determinate real accepted/total ratio otherwise (never faked percentages).
    m_busyBar = new QProgressBar(this);
    m_busyBar->setObjectName(QStringLiteral("generationProgressBusyBar"));
    m_busyBar->setTextVisible(false);
    m_busyBar->setFixedHeight(6);
    m_busyBar->setRange(0, 1);
    m_busyBar->setValue(0);
    rootLayout->addWidget(m_busyBar);

    m_steps = makeLabel(QStringLiteral("generationProgressSteps"));
    m_steps->setWordWrap(true);
    rootLayout->addWidget(m_steps);

    // Wait guidance, sanitized detail message, and cancel billing notice.
    m_waitHintLabel = makeLabel(QStringLiteral("generationProgressWaitHint"));
    m_waitHintLabel->setWordWrap(true);
    rootLayout->addWidget(m_waitHintLabel);

    m_detailLabel = makeLabel(QStringLiteral("generationProgressDetailLabel"));
    m_detailLabel->setWordWrap(true);
    rootLayout->addWidget(m_detailLabel);

    m_billingNoticeLabel = makeLabel(QStringLiteral("generationProgressBillingNotice"));
    m_billingNoticeLabel->setWordWrap(true);
    rootLayout->addWidget(m_billingNoticeLabel);

    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    retranslateUi();
    refreshTheme();
}

bool GenerationProgressWidget::isInFlightPhase(GenerationController::Phase phase)
{
    using Phase = GenerationController::Phase;
    switch (phase) {
    case Phase::Preparing:
    case Phase::Composing:
    case Phase::Waiting:
    case Phase::Parsing:
    case Phase::Validating:
        return true;
    case Phase::Idle:
    case Phase::Reviewing:
    case Phase::Accepted:
    case Phase::Rejected:
    case Phase::Cancelled:
    case Phase::Failed:
    case Phase::Completed:
        return false;
    }
    return false;
}

qint64 GenerationProgressWidget::currentTimeMs() const
{
    return m_clock ? m_clock() : m_defaultClock.elapsed();
}

void GenerationProgressWidget::setClock(Clock clock)
{
    m_clock = std::move(clock);
    if (m_timingActive) {
        m_startMs = currentTimeMs() - m_elapsedMs;
    }
}

int GenerationProgressWidget::longWaitTier() const
{
    if (m_state.phase != GenerationController::Phase::Waiting) return 0;
    const auto waitMs = !m_transfers.isEmpty()
        ? (m_transfers.last() == IAiClient::Transfer::Sent ? currentTimeMs() - m_transferStartMs : 0)
        : m_elapsedMs;
    if (waitMs >= 30000)
        return 2;
    if (waitMs >= 10000)
        return 1;
    return 0;
}

QString GenerationProgressWidget::phaseLabel(GenerationController::Phase phase)
{
    using Phase = GenerationController::Phase;
    switch (phase) {
    case Phase::Idle: return tr("Idle");
    case Phase::Preparing: return tr("Preparing workspace");
    case Phase::Composing: return tr("Composing prompt");
    case Phase::Waiting: return tr("Waiting for model");
    case Phase::Parsing: return tr("Parsing and checking code");
    case Phase::Validating: return tr("Preparing candidate files");
    case Phase::Reviewing: return tr("Awaiting review");
    case Phase::Accepted: return tr("Accepted");
    case Phase::Rejected: return tr("Rejected");
    case Phase::Cancelled: return tr("Cancelled");
    case Phase::Failed: return tr("Failed");
    case Phase::Completed: return tr("Completed");
    }
    return tr("Idle");
}

QString GenerationProgressWidget::formatElapsed(qint64 ms)
{
    const qint64 totalSec = qMax<qint64>(0, ms / 1000);
    if (totalSec < 60)
        return tr("%1s").arg(totalSec);
    const qint64 mins = totalSec / 60;
    const qint64 secs = totalSec % 60;
    return tr("%1m %2s").arg(mins).arg(secs, 2, 10, QLatin1Char('0'));
}

static QString transferLabel(IAiClient::Transfer stage)
{
    using Transfer = IAiClient::Transfer;

    switch (stage) {
    case Transfer::Started: return GenerationProgressWidget::tr("Request started");
    case Transfer::Connecting: return GenerationProgressWidget::tr("Connecting");
    case Transfer::Encrypted: return GenerationProgressWidget::tr("TLS established");
    case Transfer::Uploading: return GenerationProgressWidget::tr("Sending request");
    case Transfer::Sent: return GenerationProgressWidget::tr("Request sent");
    case Transfer::Receiving: return GenerationProgressWidget::tr("Receiving response");
    case Transfer::Received: return GenerationProgressWidget::tr("Response received");
    }
    return {};
}

void GenerationProgressWidget::setTransferProgress(IAiClient::Transfer stage, qint64 receivedBytes)
{
    if (m_state.phase != GenerationController::Phase::Waiting) return;
    // Late upload notifications must not turn a download back into a wait.
    if (!m_transfers.isEmpty() && stage < m_transfers.last()) return;
    m_receivedBytes = qMax(m_receivedBytes, receivedBytes);
    // Repeated chunks are painted by the existing 250 ms timer.
    if (!m_transfers.isEmpty() && m_transfers.last() == stage) return;
    m_transfers.append(stage);
    m_transferStartMs = currentTimeMs();
    tickElapsed();
}

void GenerationProgressWidget::setState(const GenerationProgressState &state)
{
    using Phase = GenerationController::Phase;
    const Phase previousPhase = m_prevPhase;
    const QString previousNode = m_prevNodeId;
    const qint64 previousInputElapsed = m_state.elapsedMs;
    // A rework can fail local review checks before Preparing resets the previous attempt.
    const bool failedBeforePreparing = state.phase == Phase::Failed
        && !state.requestDispatched && m_state.requestDispatched;
    m_state = state;
    if (state.phase == Phase::Idle || previousNode != state.nodeId || state.fromCache || failedBeforePreparing
        || (state.phase == Phase::Preparing && previousPhase != state.phase)) {
        m_phases.clear();
        m_transfers.clear();
        m_receivedBytes = 0;
    }
    if (isInFlightPhase(state.phase) && !m_phases.contains(state.phase))
        m_phases.append(state.phase);

    const auto now = currentTimeMs();
    const bool inFlight = isInFlightPhase(state.phase);
    if (state.phase == Phase::Idle) {
        m_elapsedMs = 0;
    } else if (!inFlight && (previousNode != state.nodeId || failedBeforePreparing)) {
        m_elapsedMs = qMax<qint64>(0, state.elapsedMs);
    } else if (inFlight && (!m_timingActive || previousNode != state.nodeId
                          || (state.phase == Phase::Preparing && previousPhase != state.phase))) {
        m_elapsedMs = qMax<qint64>(0, state.elapsedMs);
        m_startMs = now - m_elapsedMs;
    } else if (state.elapsedMs > 0 && state.elapsedMs != previousInputElapsed) {
        m_elapsedMs = state.elapsedMs;
        m_startMs = now - m_elapsedMs;
    } else if (m_timingActive) {
        m_elapsedMs = qMax<qint64>(0, now - m_startMs);
    }
    if (m_timingActive != inFlight) {
        m_timingActive = inFlight;
        if (inFlight) m_elapsedTimer->start();
        else m_elapsedTimer->stop();
    }

    m_prevPhase = state.phase;
    m_prevNodeId = state.nodeId;
    updatePresentation();
    if (previousPhase != state.phase || m_lastStyledTier != longWaitTier())
        refreshTheme();
}

void GenerationProgressWidget::tickElapsed()
{
    if (!m_timingActive)
        return;
    const int previousTier = m_lastStyledTier;
    m_elapsedMs = qMax<qint64>(0, currentTimeMs() - m_startMs);
    updateElapsedAndWaitHint();
    if (previousTier != longWaitTier())
        refreshTheme();
}

void GenerationProgressWidget::retranslateUi()
{
    m_cancelButton->setText(tr("Cancel"));
    m_cancelButton->setToolTip(
        tr("Cancel generation. Stops local waiting and skips remaining nodes; requests already sent to the provider may still incur charges."));
    m_stopFollowingButton->setText(tr("Stop following"));
    m_stopFollowingButton->setToolTip(
        tr("Stop remaining queued nodes while letting the current node finish."));
    m_retryButton->setText(tr("Retry"));
    m_resumeReviewButton->setText(tr("Resume review"));
    m_resumeReviewButton->setToolTip(
        tr("Open the pending candidate review dialog without sending a new AI request."));
    m_dismissButton->setText(tr("Dismiss"));
    m_dismissButton->setToolTip(
        tr("Hide this progress bar until the next generation activity."));
    updatePresentation();
}

void GenerationProgressWidget::updatePresentation()
{
    using Phase = GenerationController::Phase;

    QStringList contextParts;
    const QString safeProject = GenerationController::sanitizeSafeText(m_state.projectName).trimmed();
    const QString safeNodeId = GenerationController::sanitizeSafeText(m_state.nodeId).trimmed();
    const QString safeNodeName = GenerationController::sanitizeSafeText(m_state.nodeName).trimmed();
    const QString safeModel = GenerationController::sanitizeSafeText(m_state.modelName).trimmed();
    const QString safeOrigin = GenerationController::sanitizeSafeText(m_state.providerOrigin).trimmed();

    if (!safeProject.isEmpty())
        contextParts.append(safeProject);
    if (!safeNodeName.isEmpty() && !safeNodeId.isEmpty() && safeNodeName != safeNodeId)
        contextParts.append(tr("%1 (%2)").arg(safeNodeName, safeNodeId));
    else if (!safeNodeName.isEmpty())
        contextParts.append(safeNodeName);
    else if (!safeNodeId.isEmpty())
        contextParts.append(safeNodeId);

    if (!safeModel.isEmpty() && !safeOrigin.isEmpty())
        contextParts.append(tr("%1 @ %2").arg(safeModel, safeOrigin));
    else if (!safeModel.isEmpty())
        contextParts.append(safeModel);

    if (m_state.fromCache)
        contextParts.append(tr("Cached"));

    const QString contextText = contextParts.join(QStringLiteral(" · "));
    m_contextLabel->setText(contextText);
    m_contextLabel->setToolTip(contextText.toHtmlEscaped());
    m_retryButton->setToolTip(safeNodeId.isEmpty()
        ? tr("Retry generation for the failed, rejected, or cancelled node.")
        : tr("Review the model and context before retrying %1.").arg(safeNodeId.toHtmlEscaped()));

    const int completed = qMax(0, m_state.completedCount);
    const int total = qMax(0, m_state.totalCount);
    m_countLabel->setText(tr("Completed %1/%2").arg(completed).arg(total));
    // Counts come only from real progress; hide the counter until a total is known.
    m_countLabel->setVisible(total > 0);

    const int pending = qMax(0, m_state.pendingReviewCount);
    m_pendingLabel->setText(tr("Pending review: %1").arg(pending));
    m_pendingLabel->setVisible(m_state.phase != Phase::Idle);

    if (isInFlightPhase(m_state.phase)) {
        m_busyBar->setRange(0, 0);
        m_busyBar->setVisible(true);
    } else if (m_state.phase == Phase::Idle) {
        m_busyBar->setRange(0, 1);
        m_busyBar->setValue(0);
        m_busyBar->setVisible(false);
    } else {
        const int barTotal = qMax(1, total);
        const int barValue = qBound(0, completed, barTotal);
        m_busyBar->setRange(0, barTotal);
        m_busyBar->setValue(barValue);
        m_busyBar->setVisible(total > 0);
    }

    updateElapsedAndWaitHint();

    const QString safeDetail = GenerationController::sanitizeSafeText(m_state.detailMessage).trimmed();
    m_detailLabel->setText(safeDetail);
    m_detailLabel->setToolTip(safeDetail.toHtmlEscaped());
    m_detailLabel->setVisible(!safeDetail.isEmpty());

    const bool showBilling = (m_state.phase == Phase::Waiting || m_state.phase == Phase::Cancelled)
        && m_state.requestDispatched;
    if (showBilling) {
        m_billingNoticeLabel->setText(
            tr("Cancelling stops local waiting and skips remaining nodes, but requests already sent to the provider may still incur charges."));
        m_billingNoticeLabel->setVisible(true);
    } else {
        m_billingNoticeLabel->clear();
        m_billingNoticeLabel->setVisible(false);
    }

    m_cancelButton->setVisible(m_state.canCancel);
    m_cancelButton->setEnabled(m_state.canCancel);
    m_stopFollowingButton->setVisible(m_state.canStopFollowing);
    m_stopFollowingButton->setEnabled(m_state.canStopFollowing);
    m_retryButton->setVisible(m_state.canRetry);
    m_retryButton->setEnabled(m_state.canRetry);
    m_resumeReviewButton->setVisible(m_state.canResumeReview);
    m_resumeReviewButton->setEnabled(m_state.canResumeReview);
    m_dismissButton->setVisible(m_state.canDismiss);
    m_dismissButton->setEnabled(m_state.canDismiss);
}

void GenerationProgressWidget::updateElapsedAndWaitHint()
{
    using Phase = GenerationController::Phase;
    m_elapsedLabel->setText(tr("Elapsed: %1").arg(formatElapsed(m_elapsedMs)));
    m_elapsedLabel->setVisible(m_state.phase != Phase::Idle);

    using Transfer = IAiClient::Transfer;
    const bool activeTransfer = m_state.phase == Phase::Waiting && !m_transfers.isEmpty();
    QString badge = phaseLabel(m_state.phase);
    if (activeTransfer && m_transfers.last() != Transfer::Sent)
        badge = transferLabel(m_transfers.last());
    m_phaseBadge->setText(badge);

    // A bounded trace of observed events keeps short phases readable after a
    // fast reply. An interrupted stage is never marked as successful.
    QStringList steps;
    for (const auto phase : std::as_const(m_phases)) {
        if (phase == Phase::Waiting) {
            // Some clients only report controller phases. Never infer a TLS
            // handshake or a completed upload from a successful response.
            if (m_transfers.isEmpty() && m_state.phase != Phase::Waiting)
                steps.append(phaseLabel(Phase::Waiting));
            for (const auto stage : std::as_const(m_transfers)) {
                if (stage == Transfer::Started && m_transfers.size() > 1) continue;
                auto label = transferLabel(stage);
                if (stage == m_transfers.last() && m_receivedBytes > 0)
                    label += QStringLiteral(" · ") + tr("%1 bytes").arg(m_receivedBytes);
                steps.append(label);
                if (stage == Transfer::Sent && (!activeTransfer || m_transfers.last() != stage))
                    steps.append(phaseLabel(Phase::Waiting));
            }
        } else if (phase != m_state.phase) {
            // A non-streaming provider exposes no token progress. Only mark
            // code as generated once a valid module response is available.
            if (phase == Phase::Parsing && m_phases.contains(Phase::Validating))
                steps.append(tr("Code generated"));
            steps.append(phaseLabel(phase));
        }
    }
    if (activeTransfer)
        steps.append(tr("Stage: %1").arg(formatElapsed(currentTimeMs() - m_transferStartMs)));
    m_steps->setText(steps.join(QStringLiteral("  →  ")));
    m_steps->setVisible(!steps.isEmpty());

    if (activeTransfer && m_transfers.last() != Transfer::Sent) {
        m_waitHintLabel->clear();
        m_waitHintLabel->hide();
    } else if (m_state.phase == Phase::Waiting) {
        const int tier = longWaitTier();
        if (tier >= 2) {
            m_waitHintLabel->setText(
                tr("Waiting over 30s — the provider is responding slowly. You can keep waiting, cancel, or retry later."));
        } else if (tier == 1) {
            m_waitHintLabel->setText(
                tr("Waiting over 10s — model generation can take longer. You can keep waiting or cancel."));
        } else {
            m_waitHintLabel->setText(activeTransfer
                ? tr("Request sent. Waiting for model response...")
                : tr("Waiting for model response..."));
        }
        m_waitHintLabel->setVisible(true);
    } else if (m_state.fromCache && m_state.phase != Phase::Idle) {
        m_waitHintLabel->setText(
            tr("Reused existing review record (no provider request sent). Local validation and human review still apply."));
        m_waitHintLabel->setVisible(true);
    } else {
        m_waitHintLabel->clear();
        m_waitHintLabel->setVisible(false);
    }
}

void GenerationProgressWidget::refreshTheme()
{
    using Phase = GenerationController::Phase;
    const auto &c = EditorTheme::colors();
    const bool dark = EditorTheme::theme() == EditorTheme::Theme::Dark;
    m_lastStyledTier = longWaitTier();

    QColor badgeBg = c.surfaceAlt;
    QColor badgeFg = c.textMuted;
    QColor badgeBorder = c.border;
    switch (m_state.phase) {
    case Phase::Preparing:
    case Phase::Composing:
    case Phase::Waiting:
    case Phase::Parsing:
    case Phase::Validating:
        badgeBg = c.nodeHeader;
        badgeFg = c.nodeHeaderText;
        badgeBorder = QColor(dark ? QStringLiteral("#60a5fa") : QStringLiteral("#93c5fd"));
        break;
    case Phase::Reviewing:
        badgeBg = QColor(dark ? QStringLiteral("#451a03") : QStringLiteral("#fef3c7"));
        badgeFg = QColor(dark ? QStringLiteral("#fde68a") : QStringLiteral("#92400e"));
        badgeBorder = QColor(dark ? QStringLiteral("#d97706") : QStringLiteral("#f59e0b"));
        break;
    case Phase::Accepted:
    case Phase::Completed:
        badgeBg = c.diffAdded;
        badgeFg = QColor(dark ? QStringLiteral("#bbf7d0") : QStringLiteral("#166534"));
        badgeBorder = QColor(dark ? QStringLiteral("#4ade80") : QStringLiteral("#86efac"));
        break;
    case Phase::Failed:
    case Phase::Rejected:
        badgeBg = c.diffRemoved;
        badgeFg = QColor(dark ? QStringLiteral("#fecaca") : QStringLiteral("#991b1b"));
        badgeBorder = QColor(dark ? QStringLiteral("#f87171") : QStringLiteral("#fca5a5"));
        break;
    case Phase::Cancelled:
    case Phase::Idle:
        badgeBg = c.surfaceAlt;
        badgeFg = c.textMuted;
        badgeBorder = c.border;
        break;
    }

    const QColor warnBg(dark ? QStringLiteral("#422006") : QStringLiteral("#fffbeb"));
    const QColor warnFg(dark ? QStringLiteral("#fde68a") : QStringLiteral("#92400e"));
    const QColor warnBorder(dark ? QStringLiteral("#b45309") : QStringLiteral("#fcd34d"));

    QColor detailFg = c.textMuted;
    if (m_state.phase == Phase::Failed || m_state.phase == Phase::Rejected)
        detailFg = QColor(dark ? QStringLiteral("#fecaca") : QStringLiteral("#991b1b"));
    else if (m_state.phase == Phase::Accepted || m_state.phase == Phase::Completed)
        detailFg = QColor(dark ? QStringLiteral("#4ade80") : QStringLiteral("#166534"));

    const QColor waitHintFg = (m_state.phase == Phase::Waiting && m_lastStyledTier >= 2)
        ? warnFg
        : c.textMuted;

    const QString containerStyle = QStringLiteral(
        "QFrame#generationProgressWidget { background: %1; border-top: 1px solid %2; }"
        "QLabel#generationProgressContextLabel { color: %3; font-weight: 600; }"
        "QLabel#generationProgressCountLabel, QLabel#generationProgressPendingLabel, "
        "QLabel#generationProgressElapsedLabel { color: %4; }")
        .arg(c.surface.name(), c.border.name(), c.text.name(), c.textMuted.name());

    const QString badgeStyle = QStringLiteral(
        "QLabel#generationProgressPhaseBadge { background: %1; color: %2; "
        "border: 1px solid %3; border-radius: 10px; padding: 2px 8px; font-weight: 600; }")
        .arg(badgeBg.name(), badgeFg.name(), badgeBorder.name());

    const QString barStyle = QStringLiteral(
        "QProgressBar#generationProgressBusyBar { background: %1; border: 0; border-radius: 3px; }"
        "QProgressBar#generationProgressBusyBar::chunk { background: %2; border-radius: 3px; }")
        .arg(c.surfaceAlt.name(), c.accent.name());

    const QString textStyle = QStringLiteral(
        "QLabel#generationProgressWaitHint { color: %1; }"
        "QLabel#generationProgressDetailLabel { color: %2; }")
        .arg(waitHintFg.name(), detailFg.name());

    const QString billingStyle = QStringLiteral(
        "QLabel#generationProgressBillingNotice { background: %1; color: %2; "
        "border: 1px solid %3; border-radius: 4px; padding: 4px 8px; }")
        .arg(warnBg.name(), warnFg.name(), warnBorder.name());

    // Applying a style sheet synchronously delivers palette and style changes.
    const auto css = containerStyle + badgeStyle + barStyle + textStyle + billingStyle;
    if (styleSheet() != css)
        setStyleSheet(css);
}

void GenerationProgressWidget::changeEvent(QEvent *event)
{
    QFrame::changeEvent(event);
    if (!event)
        return;
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
    } else if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        refreshTheme();
    }
}
