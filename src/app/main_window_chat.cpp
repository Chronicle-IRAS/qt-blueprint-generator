#include "app/main_window.h"

#include "app/candidate_review_dialog.h"
#include "app/generation_progress_widget.h"
#include "app/p2g_chat.h"

#include <QAction>
#include <QSettings>

void MainWindow::setupChat()
{
    m_chat = new P2GChat(this);
    connect(m_chat, &P2GChat::suggestionRequested, this, [this](const QString &prompt, bool useAi) {
        suggestBlueprintEdits(prompt, useAi);
    });
    connect(m_chat, &P2GChat::checkRequested, this, [this] { m_checkAction->trigger(); });
    connect(m_chat, &P2GChat::generationRequested, this, [this] {
        // Even a single selected module goes through the explicit plan confirmation.
        showGenerationPlan(m_generateAction->isEnabled() ? selectedV2NodeId() : QString());
    });
    connect(m_chat, &P2GChat::reviewRequested, this, [this] {
        if (m_reviewDialog)
            showWorkbenchReview();
        else if (!m_firstPendingNodeId.isEmpty())
            resumeReview(m_firstPendingNodeId, /*example=*/m_offlineProject || m_offlineWorkspace);
    });
    connect(m_chat, &P2GChat::cancelRequested, this, &MainWindow::cancelGeneration);
    connect(m_chat, &P2GChat::retryRequested, this, &MainWindow::retryLastGeneration);
}

void MainWindow::updateChat()
{
    if (!m_chat)
        return;
    P2GChat::State state;
    state.projectEpoch = m_projectEpoch;
    if (!m_v2Mode) {
        m_chat->setState(state);
        return;
    }

    state.offline = m_offlineProject || m_offlineWorkspace;
    state.canSuggest = m_suggestBlueprintAction->isEnabled();
    state.suggestionHint = m_suggestBlueprintAction->toolTip();
    state.modified = isV2SemanticModified();
    state.canCheck = m_checkAction->isEnabled();
    state.canGenerate = m_planAction->isEnabled();
    state.generationHint = m_planAction->toolTip();
    if (m_reviewDialog)
        state.reviewNode = m_reviewDialog->reviewNodeId();

    if (!state.offline) {
        state.model = AiProviderSettings::load(QSettings()).model;
        if (m_generateAction->isEnabled()) {
            state.generateNode = selectedV2NodeId();
            state.generationHint = m_generateAction->toolTip();
        }

        // Reuse the controller's current operation and retry target. A canvas
        // selection change only affects the next new generation request.
        const auto &progress = m_generationProgress->state();
        state.canCancel = progress.canCancel;
        if (progress.canRetry && m_retryContext)
            state.retryNode = m_retryContext->remainingNodeIds.value(0);
        if (progress.canResumeReview && !m_reviewDialog)
            state.reviewNode = m_firstPendingNodeId;
        if (progress.phase != GenerationController::Phase::Idle) {
            const auto node = state.retryNode.isEmpty() ? progress.nodeId : state.retryNode;
            QStringList status{GenerationProgressWidget::phaseLabel(progress.phase)};
            if (!node.isEmpty())
                status << node;
            if (!progress.modelName.isEmpty())
                status << progress.modelName;
            state.status = status.join(QStringLiteral(" · "));
            state.detail = progress.detailMessage;
        }
    } else if (!m_reviewDialog && m_reviewCompute->isEnabled() && m_reviewCompute->isVisible()) {
        state.reviewNode = m_firstPendingNodeId;
    }

    if (state.status.isEmpty() && !state.reviewNode.isEmpty())
        state.status = tr("Awaiting review · %1").arg(state.reviewNode);
    if (state.status.isEmpty() && !state.canSuggest)
        state.status = state.suggestionHint;
    m_chat->setState(state);
}
