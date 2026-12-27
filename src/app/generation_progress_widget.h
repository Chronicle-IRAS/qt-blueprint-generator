#pragma once

#include "app/generation_controller.h"

#include <QElapsedTimer>
#include <QFrame>
#include <QString>
#include <functional>

class QEvent;
class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;

struct GenerationProgressState
{
    QString projectName;
    QString nodeId;
    QString nodeName;
    QString modelName;
    QString providerOrigin;
    int completedCount = 0;
    int totalCount = 0;
    int pendingReviewCount = 0;
    qint64 elapsedMs = 0;
    GenerationController::Phase phase = GenerationController::Phase::Idle;
    bool fromCache = false;
    bool hasFollowingNodes = false;
    bool requestDispatched = false;
    bool canCancel = false;
    bool canStopFollowing = false;
    bool canRetry = false;
    bool canResumeReview = false;
    bool canDismiss = false;
    QString detailMessage;
};

class GenerationProgressWidget final : public QFrame
{
    Q_OBJECT

public:
    using Clock = std::function<qint64()>;

    explicit GenerationProgressWidget(QWidget *parent = nullptr);

    void setTransferProgress(IAiClient::Transfer stage, qint64 receivedBytes);
    void setState(const GenerationProgressState &state);
    const GenerationProgressState &state() const { return m_state; }

    void setClock(Clock clock);
    void tickElapsed();
    qint64 elapsedMs() const { return m_elapsedMs; }
    int longWaitTier() const;

    void refreshTheme();
    void retranslateUi();

    static QString phaseLabel(GenerationController::Phase phase);
    static QString formatElapsed(qint64 ms);

signals:
    void cancelRequested();
    void stopFollowingRequested();
    void retryRequested();
    void resumeReviewRequested();
    void dismissRequested();

protected:
    void changeEvent(QEvent *event) override;

private:
    qint64 currentTimeMs() const;
    void updatePresentation();
    void updateElapsedAndWaitHint();
    static bool isInFlightPhase(GenerationController::Phase phase);

    GenerationProgressState m_state;
    GenerationController::Phase m_prevPhase = GenerationController::Phase::Idle;
    QString m_prevNodeId;
    QElapsedTimer m_defaultClock;
    Clock m_clock;
    QTimer *m_elapsedTimer = nullptr;
    bool m_timingActive = false;
    qint64 m_startMs = 0;
    qint64 m_elapsedMs = 0;
    int m_lastStyledTier = -1;

    QList<GenerationController::Phase> m_phases;
    QList<IAiClient::Transfer> m_transfers;
    qint64 m_receivedBytes = 0;
    qint64 m_transferStartMs = 0;
    QLabel *m_steps = nullptr;
    QLabel *m_phaseBadge = nullptr;
    QLabel *m_contextLabel = nullptr;
    QLabel *m_countLabel = nullptr;
    QLabel *m_pendingLabel = nullptr;
    QLabel *m_elapsedLabel = nullptr;
    QProgressBar *m_busyBar = nullptr;
    QLabel *m_waitHintLabel = nullptr;
    QLabel *m_detailLabel = nullptr;
    QLabel *m_billingNoticeLabel = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QPushButton *m_stopFollowingButton = nullptr;
    QPushButton *m_retryButton = nullptr;
    QPushButton *m_resumeReviewButton = nullptr;
    QPushButton *m_dismissButton = nullptr;
};
