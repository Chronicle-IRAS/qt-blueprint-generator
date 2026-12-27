#include "app/generation_plan_dialog.h"

#include "ai/ai_provider_settings.h"
#include "blueprint/blueprint_document.h"
#include "generation/generation_service.h"
#include "generation/workspace_io.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace {
enum class Decision { New, Pending, Accepted, Rejected, Invalid };

Decision decision(const QString &workspace, const QString &nodeId, const QString &identity,
                  const QJsonObject &manifest, const std::optional<ReviewSession> &review)
{
    if (manifest.isEmpty()) {
        // Only a genuinely empty workspace can start without a valid manifest.
        const QDir directory(workspace);
        return !review && directory.isReadable()
            && directory.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)
            ? Decision::New : Decision::Invalid;
    }
    if (!manifest.value("modules").toArray().contains(nodeId)) return Decision::Invalid;
    const auto batches = manifest.value("batches").toObject();
    const auto acceptedFiles = manifest.value("files").toObject();
    if (!review) {
        // Candidate persistence and opening the review are separate transactions.
        // A missing review must not quietly schedule a second paid request.
        for (const auto &value : batches) {
            const auto batch = value.toObject();
            if (batch.value("nodeId") == nodeId)
                return Decision::Invalid;
        }
        for (const auto &value : acceptedFiles)
            if (value.toObject().value("nodeId") == nodeId) return Decision::Invalid;
        return Decision::New;
    }
    if (manifest.value("blueprintSha256") != review->blueprintSha256
        || review->sourceIdentity != identity || review->versions.isEmpty())
        return Decision::Invalid;
    const auto &version = review->versions.last();
    const auto batch = batches.value(version.generationId).toObject();
    const auto files = batch.value("files").toObject();
    const bool cancelled = batch.value("state") == "cancelled";
    if (batch.value("nodeId") != nodeId || (!cancelled && batch.value("state") != "active")
        || files.isEmpty() || files.size() != version.files.size())
        return Decision::Invalid;
    bool rejected = false;
    for (const auto &file : version.files) {
        const auto record = files.value(file.relativePath).toObject();
        if (record.value("sha256") != file.candidateSha256) return Decision::Invalid;
        const auto state = record.value("state").toString();
        if (state == "pending") return cancelled ? Decision::Invalid : Decision::Pending;
        if (state == "rejected") {
            rejected = true;
            continue;
        }
        // Edited acceptance intentionally changes the digest. The formal file
        // record, not the original candidate, identifies the approved bytes.
        const auto accepted = acceptedFiles.value(file.relativePath).toObject();
        const QString path = "generated-project/" + file.relativePath;
        std::optional<QByteArray> content;
        if (state != "accepted" || accepted.value("nodeId") != nodeId
            || accepted.value("generationId") != version.generationId
            || QFileInfo(QDir(workspace).filePath(path)).size() > GenerationLimits{}.maxFileBytes
            || !WorkspaceIo::read(workspace, path, content, nullptr) || !content
            || accepted.value("sha256") != WorkspaceIo::sha256(*content))
            return Decision::Invalid;
    }
    // Cancel remaining rejects every pending file. A cancelled batch can only be retried manually.
    if (cancelled && !rejected) return Decision::Invalid;
    return rejected ? Decision::Rejected : Decision::Accepted;
}

struct ModuleState {
    GenerationPlanDialog::Request request;
    Decision decision = Decision::Invalid;
    ReviewStore::InitialStatus initial = ReviewStore::InitialStatus::Invalid;
};

ModuleState inspect(const QString &workspace, const QString &nodeId, const QString &identity,
                    const QJsonObject &manifest)
{
    ModuleState state;
    state.request.nodeId = nodeId;
    QString error;
    const auto inspection = ReviewStore::inspectInitial(workspace, nodeId, manifest, &error);
    if (!error.isEmpty()) return state;
    state.initial = inspection.status;
    state.request.initialRevision = inspection.revision;
    state.decision = decision(workspace, nodeId, identity, manifest, inspection.session);
    return state;
}
}

GenerationPlanDialog::GenerationPlanDialog(const BlueprintDocument &document, const QString &workspace,
                                           const QString &identity, const AiProviderSettings &provider,
                                           QWidget *parent)
    : QDialog(parent), m_nodes(new QListWidget(this))
{
    setObjectName("generationPlanDialog");
    setWindowTitle(tr("Generation plan"));
    resize(580, 410);
    auto *layout = new QVBoxLayout(this);
    const auto label = [this, layout](const QString &message) {
        auto *text = new QLabel(message, this);
        text->setTextFormat(Qt::PlainText);
        text->setWordWrap(true);
        layout->addWidget(text);
        return text;
    };
    auto *heading = label(tr("Choose modules to generate or resume a review"));
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    label(tr("Model %1 on %2").arg(provider.model, provider.displayOrigin()));
    label(tr("Workspace: %1").arg(workspace));
    m_nodes->setObjectName("generationPlanNodes");
    m_nodes->setWordWrap(true);
    m_nodes->setSpacing(3);
    int pending = 0;
    layout->addWidget(m_nodes);
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr)) manifest = {};
    for (const auto &node : document.nodes) {
        if (node.type != NodeType::LogicModule && node.type != NodeType::UiPage) continue;
        const auto module = inspect(workspace, node.id, identity, manifest);
        const auto state = module.decision;
        const bool selectable = state == Decision::New || state == Decision::Rejected;
        QString status;
        switch (state) {
        case Decision::New: status = tr("New"); break;
        case Decision::Pending: ++pending; status = tr("Awaiting review"); break;
        case Decision::Accepted: status = tr("Accepted"); break;
        case Decision::Rejected: status = tr("Rejected. Select this row and press Space to toggle retry."); break;
        case Decision::Invalid: status = tr("Review unavailable or outdated"); break;
        }
        // A full history prevents creating a new lineage, not opening the last one.
        const auto error = initialRequestError(module.initial);
        if ((selectable || state == Decision::Invalid) && !error.isEmpty()) status = error;
        auto *item = new QListWidgetItem(tr("%1  ·  %2  ·  %3").arg(node.name, node.id, status), m_nodes);
        item->setData(Qt::UserRole, node.id);
        item->setData(Qt::UserRole + 1, state == Decision::Pending);
        if (selectable && error.isEmpty()) {
            item->setData(Qt::UserRole + 2, QVariant::fromValue(module.request));
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(state == Decision::New ? Qt::Checked : Qt::Unchecked);
        } else {
            item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
        }
    }
    auto *count = label({});
    count->setObjectName("generationPlanCount");
    label(tr("Each request sends module instructions and contracts to the provider and may incur charges. "
             "Accept all files and close each review to continue. Closing early or rejecting a file stops the queue."));
    auto *actions = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    layout->addWidget(actions);
    auto *resume = actions->addButton(tr("Resume review"), QDialogButtonBox::ActionRole);
    resume->setObjectName("resumePlannedReview");
    auto *start = actions->addButton(tr("Start generation"), QDialogButtonBox::ActionRole);
    start->setObjectName("startGenerationPlan");
    start->setProperty("role", "primary");
    start->setToolTip(tr("Check at least one new or rejected module to start."));
    resume->setToolTip(tr("Select a module awaiting review. Resuming sends no request."));
    start->setAutoDefault(false);
    resume->setAutoDefault(false);
    actions->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    actions->button(QDialogButtonBox::Cancel)->setDefault(true);
    const auto update = [this, count, start, resume, pending] {
        const auto size = selectedNodes().size();
        count->setText(tr("Selected modules: %1    Planned AI requests: %1").arg(size)
                       + tr("    Awaiting review: %1").arg(pending));
        start->setEnabled(size > 0);
        const auto *row = m_nodes->currentItem();
        resume->setEnabled(row && row->data(Qt::UserRole + 1).toBool());
    };
    connect(m_nodes, &QListWidget::itemChanged, this, update);
    connect(m_nodes, &QListWidget::currentRowChanged, this, update);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(start, &QPushButton::clicked, this, &QDialog::accept);
    connect(resume, &QPushButton::clicked, this, [this] {
        m_resumeNode = m_nodes->currentItem()->data(Qt::UserRole).toString();
        accept();
    });
    if (m_nodes->count()) m_nodes->setCurrentRow(0);
    update();
}

QVector<GenerationPlanDialog::Request> GenerationPlanDialog::selectedNodes() const
{
    QVector<Request> requests;
    for (int i = 0; i < m_nodes->count(); ++i) {
        const auto *item = m_nodes->item(i);
        if (item->flags().testFlag(Qt::ItemIsUserCheckable) && item->checkState() == Qt::Checked)
            requests.append(item->data(Qt::UserRole + 2).value<Request>());
    }
    return requests;
}

QString GenerationPlanDialog::initialRequestError(ReviewStore::InitialStatus status)
{
    switch (status) {
    case ReviewStore::InitialStatus::Ready: return {};
    case ReviewStore::InitialStatus::HistoryFull: return tr("Review history full. Use a new workspace.");
    case ReviewStore::InitialStatus::PendingBatch:
        return tr("Candidate missing its review. Keep this workspace and use a new one.");
    case ReviewStore::InitialStatus::Invalid: return tr("Review unavailable or outdated");
    }
    Q_UNREACHABLE();
}

bool GenerationPlanDialog::canRequest(const QString &workspace, const Request &expected, const QString &identity)
{
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr)) manifest = {};
    const auto current = inspect(workspace, expected.nodeId, identity, manifest);
    return current.initial == ReviewStore::InitialStatus::Ready
        && (current.decision == Decision::New || current.decision == Decision::Rejected)
        && current.request.initialRevision == expected.initialRevision;
}

bool GenerationPlanDialog::accepted(const QString &workspace, const QString &nodeId, const QString &identity,
                                    const QString &sessionId)
{
    QJsonObject manifest;
    if (sessionId.isEmpty() || !WorkspaceIo::loadManifest(workspace, manifest, nullptr)) return false;
    const auto current = inspect(workspace, nodeId, identity, manifest);
    return current.request.initialRevision.reviewId == sessionId && current.decision == Decision::Accepted;
}
