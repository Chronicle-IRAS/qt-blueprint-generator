#include "app/main_window.h"

#include "app/blueprint_v2_edit_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "app/blueprint_v2_view.h"
#include "app/blueprint_welcome_panel.h"
#include "app/p2g_draft.h"

#include <QAction>
#include <QLineEdit>
#include <QStatusBar>

void MainWindow::startHomeDraft(const QString &prompt, bool useAi)
{
    if (m_homeDraft || !m_welcome->isVisibleTo(this) || !m_newV2Action->isEnabled()
        || !m_v2Operation.isEmpty() || m_v2Dialog || m_newPaths) return;
    if (prompt.trimmed().isEmpty() || prompt.size() > 4096) {
        m_welcome->focusPrompt();
        return;
    }

    const QPointer<MainWindow> owner(this);
    const auto current = [owner, project = m_projectEpoch, document = m_v2DocumentEpoch,
                          semantic = m_v2SemanticEpoch, serial = m_v2LoadSerial,
                          input = m_welcome->prompt(), mode = m_welcome->useAi()] {
        return owner && owner->m_welcome->isVisibleTo(owner) && owner->m_newV2Action->isEnabled()
            && owner->m_v2Operation.isEmpty() && !owner->m_v2Dialog && !owner->m_newPaths
            && project == owner->m_projectEpoch && document == owner->m_v2DocumentEpoch
            && semantic == owner->m_v2SemanticEpoch && serial == owner->m_v2LoadSerial
            && input == owner->m_welcome->prompt() && mode == owner->m_welcome->useAi();
    };
    const auto online = [owner, current] {
        return current() && !owner->isOfflineContext(owner->m_workspacePathEdit->text());
    };
    BlueprintSuggestionContext context{m_v2NodeExecutable, m_v2ReaderEntry, m_currentLanguage, m_v2TimeoutMs,
                                        {}, {}, {}, {}, {}, m_generationController->clientFactory(), current, online};
    auto *draft = new P2GDraft(std::move(context), prompt, useAi, this);
    m_homeDraft = draft;
    m_welcome->setDraftFeedback({});
    connect(draft, &P2GDraft::finished, this, [this, draft, current](bool confirmed, const QString &error) {
        if (m_homeDraft != draft) return;
        if (current()) {
            m_welcome->setPrompt(draft->prompt());
            m_welcome->setUseAi(draft->useAi());
            if (confirmed) {
                createHomeDraft(draft);
                return;
            }
            m_welcome->setDraftFeedback(error);
            m_welcome->focusPrompt();
        }
        m_homeDraft.clear();
        draft->deleteLater();
    }, Qt::SingleShotConnection);
    draft->start();
}

void MainWindow::createHomeDraft(P2GDraft *draft)
{
    m_newPaths = draft->takePaths();
    const auto directory = m_newPaths->blueprint();
    const auto finish = [this, draft] {
        if (m_homeDraft == draft) m_homeDraft.clear();
        draft->deleteLater();
    };
    // createV2Project owns the existing unsaved-changes prompt, asynchronous
    // save continuation, workspace discard check and safe folder transaction.
    connect(this, &MainWindow::v2CreateFinished, draft,
            [this, draft, paths = m_newPaths.get(), directory, finish](bool created) {
        if (m_newPaths.get() == paths) m_newPaths.reset();
        if (!created || m_homeDraft != draft || !m_v2Mode || m_v2Directory != directory) {
            finish();
            return;
        }
        const auto unchanged = [this, draft, directory, project = m_projectEpoch,
                                document = m_v2DocumentEpoch, semantic = m_v2SemanticEpoch] {
            return m_homeDraft == draft && m_v2Mode && m_v2Directory == directory
                && project == m_projectEpoch && document == m_v2DocumentEpoch
                && semantic == m_v2SemanticEpoch && !m_v2Uncertain && m_v2Operation.isEmpty()
                && !m_v2Dialog && m_v2Edits.isEmpty()
                // Compare the actual parsed content. Optional transport metadata
                // is not part of the project the user confirmed.
                && m_v2Accepted.value("readResult") == m_v2Baseline.value("readResult")
                && draft->matchesProject(directory, m_v2Baseline, m_v2Registry);
        };
        if (!unchanged()) {
            statusBar()->showMessage(tr("The project changed. Request a new preview."));
            finish();
            emit v2PreviewFinished(false);
            return;
        }

        // Replay the very same operations on the newly named project. The
        // normal preview path adds one unsaved semantic undo step, only after
        // the reader returns the exact graph that was shown at home.
        ++m_v2InteractionEpoch;
        m_v2PendingPreview = {V2PreviewSource::Topology, draft->edits(),
                              [draft, unchanged](const QJsonObject &reply) {
            return unchanged() && draft->matchesPreview(reply);
        }};
        m_v2Operation = QStringLiteral("preview");
        updateModePermissions();
        connect(this, &MainWindow::v2PreviewFinished, draft,
                [this, draft, directory, finish](bool applied) {
            if (applied && m_homeDraft == draft && m_v2Directory == directory
                && m_v2Edits == draft->edits() && draft->matchesPreview(m_v2Accepted)) {
                finishHomeDraft(draft->prompt(), draft->summary(), draft->useAi());
                m_v2View->fitView();
                statusBar()->showMessage(tr("Blueprint updated. Check the canvas and save before generating code."));
            }
            finish();
        }, Qt::SingleShotConnection);
        m_v2Reader->preview(m_v2BaselineSourceText, draft->edits(), m_v2Registry);
    }, Qt::SingleShotConnection);
    createV2Project(directory, draft->projectId(), draft->projectName(), draft->targetId(), draft->registry());
}
