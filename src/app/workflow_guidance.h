#pragma once

#include "ai/ai_credential_store.h"
#include "ai/ai_provider_settings.h"
#include "blueprint/blueprint_document.h"
#include "blueprint/blueprint_serializer.h"
#include "generation/generation_service.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QVector>

#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

namespace WorkflowGuidance {

enum class WorkspaceKind {
    EmptyPath,
    InvalidPath,
    NotGenerated,
    WrongWorkspace,
    PendingReview,
    ReviewBlocked,
    IncompleteModules,
    ReadyToBuild
};

enum class AiConfigState {
    NotNeeded,
    Ready,
    MissingCredential,
    InvalidSettings
};

enum class Phase {
    RunningApp,
    Building,
    Reviewing,
    Generating,
    UncertainSave,
    UnsavedChanges,
    Checking,
    CheckFailed,
    Exported,
    ReadyToRun,
    RunNeedsSingleConfig,
    RunNeedsRebuild,
    WorkspaceInvalid,
    WorkspaceMismatch,
    WorkspaceMissing,
    PendingReview,
    ReviewBlocked,
    AiSetupRequired,
    LocalScaffoldNeeded,
    IncompleteModules,
    ReadyToBuild,
    OfflineExample
};

struct WorkspaceInspection {
    WorkspaceKind kind = WorkspaceKind::EmptyPath;
    int totalModules = 0;
    int acceptedModules = 0;
    int pendingModules = 0;
    int rejectedModules = 0;
    int remainingModules = 0;
    int blockedModules = 0;
    bool earlierBlueprint = false;
    QString firstPendingNodeId;
    QString firstBlockedNodeId;
    QString blockedReason;
    QString userDetail;
    QString technicalDetail;
};

struct AiConfigInspection {
    AiConfigState state = AiConfigState::NotNeeded;
    QString userDetail;
    QString technicalDetail;
};

struct Input {
    bool v2Mode = false;
    bool writable = true;
    QString readOnlyReason;
    bool offline = false;
    bool uncertain = false;
    bool semanticModified = false;
    bool compiling = false;
    bool compiledReady = false;
    bool checkFailed = false;
    QString compileHint;
    QString compileTechnicalDetail;
    bool runtimeRunning = false;
    bool building = false;
    bool reviewing = false;
    bool generating = false;
    bool hasPlan = false;
    int planCurrent = 0;
    int planTotal = 0;
    QString planNodeId;
    bool canBuild = false;
    bool canRun = false;
    QString runUnavailableReason;
    bool requiresSingleConfigBuild = false;
    bool exported = false;
    bool hasAiModules = false;
    bool runtimeGeneratableSelected = false;
    bool canRestoreOriginalWorkspace = false;
    bool restoreTargetVerified = false;
    QString workspacePath;
    QString expectedWorkspacePath;
    QString lastGenerationError;
    WorkspaceInspection workspace;
    AiConfigInspection aiConfig;
};

struct Result {
    Phase phase = Phase::UnsavedChanges;
    QString statusText;
    QString nextStepLabel;
    QString nextStepTooltip;
    QString summaryNext;
    QString statusTooltip;
    QString technicalDetail;
};

// Lightweight event filter without meta-object macros so header-only usage stays moc-free.
class VisibilityRefreshFilter final : public QObject {
public:
    explicit VisibilityRefreshFilter(std::function<void()> onChange, QObject *parent = nullptr)
        : QObject(parent), m_onChange(std::move(onChange))
    {
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::ShowToParent || event->type() == QEvent::HideToParent) {
            if (m_onChange)
                m_onChange();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    std::function<void()> m_onChange;
};

inline QString directoryPurposeText()
{
    return QCoreApplication::translate("MainWindow", "Directory roles (keep all three separate from the blueprint project and never nested inside each other):\n"
        "- Workspace root: stores generated project source code, AI candidates, and review records.\n"
        "- Build directory: stores CMake build cache and compiled application binaries.\n"
        "- Empty export directory: receives a standalone, independently buildable project copy (must be empty before export).");
}

inline QString errorHint(const QString &code, const QString &secondary = {})
{
    if (code.contains(QLatin1String("NODE_COUNT")))
        return QCoreApplication::translate("MainWindow", "Keep one Start and one End node, connect the steps and press F5.");
    if (code.contains(QLatin1String("CONTROL_FLOW")))
        return QCoreApplication::translate("MainWindow", "Connect all steps in order without branches or loops, then press F5.");
    if (code.startsWith(QLatin1String("QT_UI_PAGE")))
        return QCoreApplication::translate("MainWindow", "Keep one page and connect it directly before the End node, then press F5.");
    if (code.contains(QLatin1String("QT_DATA")))
        return QCoreApplication::translate("MainWindow", "Connect the input to a matching output of the previous step. If it has none, put a logic module in between.");
    if (code == QLatin1String("EDGE_KIND"))
        return QCoreApplication::translate("MainWindow", "Connect execution ports to execution ports and data ports to data ports.");
    if (code == QLatin1String("EDGE_TYPE"))
        return QCoreApplication::translate("MainWindow", "These ports carry different types of data. Connect ports of the same type.");
    if (code == QLatin1String("EDGE_CROSS_UNIT"))
        return QCoreApplication::translate("MainWindow", "Nodes from different units cannot be connected. Connect nodes within the same unit.");
    if (code == QLatin1String("PORT_CARDINALITY"))
        return QCoreApplication::translate("MainWindow", "This port has as many connections as it allows. Delete one before adding another.");
    if (code == QLatin1String("NODE_NOT_FOUND") || code == QLatin1String("PORT_NOT_FOUND")
        || code == QLatin1String("PORT_DIRECTION"))
        return QCoreApplication::translate("MainWindow", "A connection points to a missing or incompatible port. Reconnect the steps and press F5.");
    if (code.startsWith(QLatin1String("PLUGIN_")) || code == QLatin1String("TARGET_UNKNOWN")
        || code == QLatin1String("NODE_DEFINITION_UNKNOWN"))
        return QCoreApplication::translate("MainWindow", "The node library does not match this project. Open the project again with the library it was created with.");
    if (code == QLatin1String("IO_ERROR"))
        return QCoreApplication::translate("MainWindow", "Check the free disk space and folder permissions, close other programs that use the project file, then retry.");
    if (code == QLatin1String("PATH_UNSAFE"))
        return QCoreApplication::translate("MainWindow", "Use an ordinary folder on a local drive, without links or junctions.");
    if (code == QLatin1String("ENCODING_INVALID"))
        return QCoreApplication::translate("MainWindow", "Convert the project file to UTF-8 without a byte order mark, then open it again.");
    if (code == QLatin1String("EXISTING_REJECTED"))
        return QCoreApplication::translate("MainWindow", "The project file is damaged or is not a supported blueprint. Restore a backup, then open it again.");
    if (code.contains(QLatin1String("PROPERT")))
        return QCoreApplication::translate("MainWindow", "Check the property value and type in Edit properties.");
    if (code.contains(QLatin1String("CONFLICT")))
        return QCoreApplication::translate("MainWindow", "The project changed on disk. Save a copy before reopening it.");
    if (code.contains(QLatin1String("DIRECTORY")))
        return QCoreApplication::translate("MainWindow", "Choose an empty, writable project directory.");
    if (code.contains(QLatin1String("DUPLICATE")))
        return QCoreApplication::translate("MainWindow", "Fix duplicate identifiers in the project file or restore a backup.");
    if (code.contains(QLatin1String("COMPILE_")))
        return QCoreApplication::translate("MainWindow", "Check the editor installation and press F5 to retry.");
    if (code == QLatin1String("READ_ONLY") || code == QLatin1String("NOT_WRITABLE"))
        return QCoreApplication::translate("MainWindow", "This project is read-only. Copy it to a writable folder or use Save As to make edits; you can still review, build, or export.");
    if (code == QLatin1String("CREDENTIAL_UNAVAILABLE") || code == QLatin1String("AI_NOT_CONFIGURED")
        || code == QLatin1String("AI_SETTINGS_INVALID"))
        return QCoreApplication::translate("MainWindow", "Configure AI Settings before generating modules (local F5 checks are free), or try the offline example.");
    if (code == QLatin1String("WORKSPACE_MISMATCH"))
        return QCoreApplication::translate("MainWindow", "Generated workspace does not match this Blueprint. Switch back to the original workspace if you already generated code, or choose an empty workspace to generate.");
    if (code == QLatin1String("WORKSPACE_INVALID"))
        return QCoreApplication::translate("MainWindow", "Choose a regular local workspace folder that is separate from the blueprint project directory.");
    if (code == QLatin1String("SOURCE_NOT_GENERATED") || code == QLatin1String("WORKSPACE_EMPTY"))
        return QCoreApplication::translate("MainWindow", "No generated source code was found in this workspace yet. Open Generation plan first, or restore the original workspace.");
    if (code == QLatin1String("REVIEW_PENDING"))
        return QCoreApplication::translate("MainWindow", "Generated candidates are awaiting local review. Resume review to accept them without sending a new AI request.");
    if (code == QLatin1String("REVIEW_REJECTED"))
        return QCoreApplication::translate("MainWindow", "Some generated modules were rejected or incomplete. Open Generation plan to retry only the unfinished modules.");
    if (!secondary.isEmpty())
        return errorHint(secondary);
    return QCoreApplication::translate("MainWindow", "Check the project file, node properties and connections, then retry.");
}

// Pure local, zero-secret-read AI configuration check.
// Never invokes Win32 CredReadW during UI refresh.
inline AiConfigInspection inspectAiConfig(bool offline, bool hasAiModules)
{
    AiConfigInspection out;
    if (offline || !hasAiModules) {
        out.state = AiConfigState::NotNeeded;
        return out;
    }
    const AiProviderSettings settings = AiProviderSettings::load(QSettings{});
    QString validationError;
    if (!settings.validate(&validationError)) {
        out.state = AiConfigState::InvalidSettings;
        out.userDetail = QCoreApplication::translate("MainWindow", "Configure AI Settings before generating modules (local F5 checks are free), or try the offline example.");
        out.technicalDetail = QStringLiteral("AI_SETTINGS_INVALID: %1").arg(validationError);
        return out;
    }
    switch (settings.credentialSource) {
    case AiCredentialSource::Environment:
        if (qEnvironmentVariableIsEmpty("BLUEPRINT_AI_API_KEY")) {
            out.state = AiConfigState::MissingCredential;
            out.userDetail = QCoreApplication::translate("MainWindow", "Configure AI Settings or set BLUEPRINT_AI_API_KEY before generating (local F5 checks are free), or try the offline example.");
            out.technicalDetail = QStringLiteral("CREDENTIAL_UNAVAILABLE: BLUEPRINT_AI_API_KEY is not set");
            return out;
        }
        out.state = AiConfigState::Ready;
        return out;
    case AiCredentialSource::Session: {
        // Pure in-memory session status check; does not read OS credentials.
        const auto status = AiCredentialStore::instance().status(AiCredentialSource::Session);
        const QString expectedOrigin = AiCredentialStore::origin(settings.endpoint);
        if (!status.present || status.invalid || status.origin != expectedOrigin) {
            out.state = AiConfigState::MissingCredential;
            out.userDetail = QCoreApplication::translate("MainWindow", "Enter a session API key in AI Settings before generating (local F5 checks are free), or try the offline example.");
            out.technicalDetail = QStringLiteral("CREDENTIAL_UNAVAILABLE: session key missing or endpoint origin mismatch");
            return out;
        }
        out.state = AiConfigState::Ready;
        return out;
    }
    case AiCredentialSource::WindowsCredential:
        // Never call CredReadW on UI refresh; treat validated WindowsCredential settings as configured.
        out.state = AiConfigState::Ready;
        return out;
    case AiCredentialSource::Unknown:
        break;
    }
    out.state = AiConfigState::InvalidSettings;
    out.userDetail = QCoreApplication::translate("MainWindow", "Configure AI Settings before generating modules (local F5 checks are free), or try the offline example.");
    out.technicalDetail = QStringLiteral("AI_NOT_CONFIGURED: unknown credential source");
    return out;
}

namespace detail {

enum class ModuleDecision { New, Pending, Accepted, Rejected, Invalid };

// Mirrors GenerationPlanDialog::decision() so workflow status and plan review stay strictly aligned.
inline ModuleDecision evaluateModuleDecision(const QString &workspace,
                                             const QString &nodeId,
                                             const QString &sourceIdentity,
                                             const QJsonObject &manifest,
                                             const std::optional<ReviewSession> &review)
{
    if (manifest.isEmpty()) {
        const QDir directory(workspace);
        return !review && directory.isReadable()
            && directory.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)
            ? ModuleDecision::New : ModuleDecision::Invalid;
    }
    if (!manifest.value(QStringLiteral("modules")).toArray().contains(nodeId))
        return ModuleDecision::Invalid;
    const QJsonObject batches = manifest.value(QStringLiteral("batches")).toObject();
    const QJsonObject acceptedFiles = manifest.value(QStringLiteral("files")).toObject();
    if (!review) {
        for (const QJsonValue &value : batches) {
            if (value.toObject().value(QStringLiteral("nodeId")) == nodeId)
                return ModuleDecision::Invalid;
        }
        for (const QJsonValue &value : acceptedFiles) {
            if (value.toObject().value(QStringLiteral("nodeId")) == nodeId)
                return ModuleDecision::Invalid;
        }
        return ModuleDecision::New;
    }
    if (manifest.value(QStringLiteral("blueprintSha256")) != review->blueprintSha256
        || review->sourceIdentity != sourceIdentity || review->versions.isEmpty()) {
        return ModuleDecision::Invalid;
    }
    const auto &version = review->versions.last();
    const QJsonObject batch = batches.value(version.generationId).toObject();
    const QJsonObject files = batch.value(QStringLiteral("files")).toObject();
    const bool cancelled = batch.value(QStringLiteral("state")) == QLatin1String("cancelled");
    if (batch.value(QStringLiteral("nodeId")) != nodeId
        || (!cancelled && batch.value(QStringLiteral("state")) != QLatin1String("active"))
        || files.isEmpty() || files.size() != version.files.size()) {
        return ModuleDecision::Invalid;
    }
    bool rejected = false;
    for (const auto &file : version.files) {
        const QJsonObject record = files.value(file.relativePath).toObject();
        if (record.value(QStringLiteral("sha256")) != file.candidateSha256)
            return ModuleDecision::Invalid;
        const QString state = record.value(QStringLiteral("state")).toString();
        if (state == QLatin1String("pending"))
            return cancelled ? ModuleDecision::Invalid : ModuleDecision::Pending;
        if (state == QLatin1String("rejected")) {
            rejected = true;
            continue;
        }
        const QJsonObject accepted = acceptedFiles.value(file.relativePath).toObject();
        const QString path = QStringLiteral("generated-project/") + file.relativePath;
        std::optional<QByteArray> content;
        if (state != QLatin1String("accepted")
            || accepted.value(QStringLiteral("nodeId")) != nodeId
            || accepted.value(QStringLiteral("generationId")) != version.generationId
            || QFileInfo(QDir(workspace).filePath(path)).size() > GenerationLimits{}.maxFileBytes
            || !WorkspaceIo::read(workspace, path, content, nullptr) || !content
            || accepted.value(QStringLiteral("sha256")) != WorkspaceIo::sha256(*content)) {
            return ModuleDecision::Invalid;
        }
    }
    if (cancelled && !rejected)
        return ModuleDecision::Invalid;
    return rejected ? ModuleDecision::Rejected : ModuleDecision::Accepted;
}

inline QString appendReadOnlyGuidance(const QString &base, bool writable)
{
    if (writable)
        return base;
    const QString note = QCoreApplication::translate("MainWindow", "Read-only project: copy or use Save As to edit; reviewing, building, and exporting remain available.");
    return base.isEmpty() ? note : (base + QLatin1Char(' ') + note);
}

} // namespace detail

// Cheap manifest + blueprint snapshot check without hashing module files.
// Used to verify a restore target before promising that generated code is reusable.
// Diagnose only after both manifest references authenticate the saved bytes.
// The old snapshot is never used as authorization to build or replace files.
inline QString workspaceDifference(const QJsonObject &manifest, const std::optional<QByteArray> &snapshot,
                                   const BlueprintDocument &current, bool *sameProject = nullptr)
{
    const auto digest = snapshot ? WorkspaceIo::sha256(*snapshot) : QString();
    if (manifest.value("version") != 2 || !snapshot || manifest.value("blueprintSha256") != digest
        || manifest.value("protectedFiles").toObject().value("src/contracts/source-blueprint.json") != digest)
        return QCoreApplication::translate("MainWindow", "Generated workspace snapshot is missing or damaged. Keep the files and restore a verified backup or use an empty folder.");
    const auto previous = BlueprintSerializer::fromJson(*snapshot);
    if (!previous || previous->projectId != current.projectId)
        return QCoreApplication::translate("MainWindow", "Generated workspace belongs to another or unknown project (%1). Files are unchanged. Select the matching workspace or an empty folder.")
            .arg(previous ? previous->projectId : QStringLiteral("?"));
    if (sameProject) *sameProject = true;
    QStringList changes;
    QHash<QString, BlueprintNode> old;
    for (const auto &node : previous->nodes) old.insert(node.id, node);
    for (const auto &node : current.nodes) {
        if (!old.contains(node.id)) {
            changes << QCoreApplication::translate("MainWindow", "added node %1").arg(node.id);
            continue;
        }
        const auto before = old.take(node.id);
        if (before.name != node.name)
            changes << QCoreApplication::translate("MainWindow", "node name (%1)").arg(node.id);
        if (before.description != node.description)
            changes << QCoreApplication::translate("MainWindow", "description (%1)").arg(node.id);
        if (before.type != node.type || before.inputs != node.inputs || before.outputs != node.outputs
            || before.constraints != node.constraints || before.acceptanceCriteria != node.acceptanceCriteria)
            changes << QCoreApplication::translate("MainWindow", "node contract (%1)").arg(node.id);
    }
    if (!old.isEmpty())
        changes << QCoreApplication::translate("MainWindow", "removed nodes (%1)").arg(old.size());
    if (previous->edges != current.edges)
        changes << QCoreApplication::translate("MainWindow", "connections");
    if (changes.isEmpty() || previous->projectName != current.projectName || previous->target != current.target)
        changes << QCoreApplication::translate("MainWindow", "project settings");
    return QCoreApplication::translate("MainWindow", "Generated workspace for %1 (%2) uses an earlier Blueprint. Changed: %3. To keep the old source, restore that Blueprint or use Prepare output folders and open Generation plan. New AI requests may cost money.")
        .arg(previous->projectName, previous->projectId, changes.mid(0, 4).join(QStringLiteral(", ")));
}

inline bool workspaceMatchesBlueprintSnapshot(const QString &workspace, BlueprintDocument document,
                                              QString *technicalDetail = nullptr)
{
    QJsonObject manifest;
    QString manifestError;
    if (!WorkspaceIo::loadManifest(workspace, manifest, &manifestError)) {
        if (technicalDetail)
            *technicalDetail = QStringLiteral("WORKSPACE_MISMATCH: %1").arg(manifestError);
        return false;
    }
    const QString snapshotPath = QStringLiteral("src/contracts/source-blueprint.json");
    std::optional<QByteArray> snapshot;
    QString snapshotError;
    if (!WorkspaceIo::read(workspace, QStringLiteral("generated-project/") + snapshotPath, snapshot, &snapshotError)) {
        if (technicalDetail)
            *technicalDetail = QStringLiteral("WORKSPACE_MISMATCH: %1").arg(snapshotError);
        return false;
    }
    std::sort(document.nodes.begin(), document.nodes.end(),
              [](const BlueprintNode &a, const BlueprintNode &b) { return a.id < b.id; });
    std::sort(document.edges.begin(), document.edges.end(),
              [](const BlueprintEdge &a, const BlueprintEdge &b) { return a.id < b.id; });
    const QByteArray source = BlueprintSerializer::toJson(document);
    const QString digest = WorkspaceIo::sha256(source);
    const bool matches = manifest.value(QStringLiteral("version")) == 2 && snapshot && *snapshot == source
        && manifest.value(QStringLiteral("blueprintSha256")).toString() == digest
        && manifest.value(QStringLiteral("protectedFiles")).toObject().value(snapshotPath).toString() == digest;
    if (!matches && technicalDetail)
        *technicalDetail = QStringLiteral("WORKSPACE_MISMATCH: snapshot digest differs");
    return matches;
}

inline WorkspaceInspection inspectWorkspace(const QString &workspace,
                                            BlueprintDocument document,
                                            const QString &sourceIdentity,
                                            bool pathValid,
                                            const QString &pathError = {},
                                            const QString &pathTechnicalDetail = {})
{
    WorkspaceInspection result;
    QVector<QString> moduleIds;
    for (const auto &node : document.nodes) {
        if (node.type == NodeType::LogicModule || node.type == NodeType::UiPage)
            moduleIds.append(node.id);
    }
    result.totalModules = int(moduleIds.size());

    if (workspace.trimmed().isEmpty()) {
        result.kind = WorkspaceKind::EmptyPath;
        result.remainingModules = result.totalModules;
        result.userDetail = QCoreApplication::translate("MainWindow", "Choose a workspace directory or use Prepare output folders.");
        result.technicalDetail = QStringLiteral("WORKSPACE_EMPTY");
        return result;
    }

    if (!pathValid) {
        result.kind = WorkspaceKind::InvalidPath;
        result.remainingModules = result.totalModules;
        result.userDetail = pathError.isEmpty()
            ? QCoreApplication::translate("MainWindow", "Choose a regular local workspace folder that is separate from the blueprint project directory.")
            : pathError;
        result.technicalDetail = pathTechnicalDetail.isEmpty()
            ? QStringLiteral("WORKSPACE_INVALID: %1 (%2)").arg(result.userDetail, workspace)
            : QStringLiteral("WORKSPACE_INVALID: %1").arg(pathTechnicalDetail);
        return result;
    }

    const QFileInfo dirInfo(workspace);
    if (!dirInfo.exists()) {
        result.kind = WorkspaceKind::NotGenerated;
        result.remainingModules = result.totalModules;
        result.userDetail = QCoreApplication::translate("MainWindow", "Workspace has no generated source yet.");
        result.technicalDetail = QStringLiteral("SOURCE_NOT_GENERATED: directory does not exist (%1)").arg(workspace);
        return result;
    }
    if (!dirInfo.isDir()) {
        result.kind = WorkspaceKind::InvalidPath;
        result.remainingModules = result.totalModules;
        result.userDetail = QCoreApplication::translate("MainWindow", "Generated workspace must be a directory.");
        result.technicalDetail = QStringLiteral("WORKSPACE_INVALID: not a directory (%1)").arg(workspace);
        return result;
    }

    const QDir dir(workspace);
    if (dir.isReadable() && dir.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        result.kind = WorkspaceKind::NotGenerated;
        result.remainingModules = result.totalModules;
        result.userDetail = QCoreApplication::translate("MainWindow", "Workspace is empty; source code has not been generated yet.");
        result.technicalDetail = QStringLiteral("SOURCE_NOT_GENERATED: empty workspace (%1)").arg(workspace);
        return result;
    }

    QJsonObject manifest;
    QString manifestError;
    if (!WorkspaceIo::loadManifest(workspace, manifest, &manifestError)) {
        result.kind = WorkspaceKind::WrongWorkspace;
        result.remainingModules = result.totalModules;
        result.userDetail = QCoreApplication::translate("MainWindow", "Generated workspace is missing a valid generation manifest or belongs to other files.");
        result.technicalDetail = QStringLiteral("WORKSPACE_MISMATCH: %1 (%2)").arg(manifestError, workspace);
        return result;
    }

    const QString snapshotPath = QStringLiteral("src/contracts/source-blueprint.json");
    std::optional<QByteArray> snapshot;
    QString snapshotError;
    if (!WorkspaceIo::read(workspace, QStringLiteral("generated-project/") + snapshotPath, snapshot, &snapshotError)) {
        result.kind = WorkspaceKind::WrongWorkspace;
        result.remainingModules = result.totalModules;
        result.userDetail = QCoreApplication::translate("MainWindow", "Generated workspace could not be verified.");
        result.technicalDetail = QStringLiteral("WORKSPACE_MISMATCH: %1 (%2)").arg(snapshotError, workspace);
        return result;
    }

    std::sort(document.nodes.begin(), document.nodes.end(),
              [](const BlueprintNode &a, const BlueprintNode &b) { return a.id < b.id; });
    std::sort(document.edges.begin(), document.edges.end(),
              [](const BlueprintEdge &a, const BlueprintEdge &b) { return a.id < b.id; });
    const QByteArray source = BlueprintSerializer::toJson(document);
    const QString digest = WorkspaceIo::sha256(source);
    if (manifest.value(QStringLiteral("version")) != 2
        || !snapshot || *snapshot != source
        || manifest.value(QStringLiteral("blueprintSha256")).toString() != digest
        || manifest.value(QStringLiteral("protectedFiles")).toObject().value(snapshotPath).toString() != digest) {
        result.kind = WorkspaceKind::WrongWorkspace;
        result.remainingModules = result.totalModules;
        result.userDetail = workspaceDifference(manifest, snapshot, document, &result.earlierBlueprint);
        result.technicalDetail = QStringLiteral("WORKSPACE_MISMATCH: expected sha256=%1, manifest sha256=%2, version=%3")
                                     .arg(digest,
                                          manifest.value(QStringLiteral("blueprintSha256")).toString(),
                                          QString::number(manifest.value(QStringLiteral("version")).toInt()));
        return result;
    }

    if (moduleIds.isEmpty()) {
        result.kind = WorkspaceKind::ReadyToBuild;
        result.userDetail = QCoreApplication::translate("MainWindow", "Local project files are ready to build.");
        return result;
    }

    for (const QString &nodeId : moduleIds) {
        QString reviewError;
        const auto inspection = ReviewStore::inspectInitial(workspace, nodeId, manifest, &reviewError);
        const auto decision = !reviewError.isEmpty()
            ? detail::ModuleDecision::Invalid
            : detail::evaluateModuleDecision(workspace, nodeId, sourceIdentity, manifest, inspection.session);
        // HistoryFull, PendingBatch and Invalid block a new or broken module in
        // the generation plan, so they must never be advertised as generatable.
        const bool initialBlocked = inspection.status == ReviewStore::InitialStatus::HistoryFull
            || inspection.status == ReviewStore::InitialStatus::PendingBatch
            || inspection.status == ReviewStore::InitialStatus::Invalid;
        switch (decision) {
        case detail::ModuleDecision::Pending:
            ++result.pendingModules;
            if (result.firstPendingNodeId.isEmpty())
                result.firstPendingNodeId = nodeId;
            break;
        case detail::ModuleDecision::Accepted:
            ++result.acceptedModules;
            break;
        case detail::ModuleDecision::Rejected:
            if (initialBlocked) {
                ++result.blockedModules;
                if (result.firstBlockedNodeId.isEmpty())
                    result.firstBlockedNodeId = nodeId;
                if (result.blockedReason.isEmpty()) {
                    result.blockedReason = inspection.status == ReviewStore::InitialStatus::HistoryFull
                        ? QCoreApplication::translate("MainWindow", "Review history full. Use a new workspace.")
                        : inspection.status == ReviewStore::InitialStatus::PendingBatch
                            ? QCoreApplication::translate("MainWindow", "Candidate missing its review. Keep this workspace and use a new one.")
                            : QCoreApplication::translate("MainWindow", "Review unavailable or outdated");
                }
            } else {
                ++result.rejectedModules;
                ++result.remainingModules;
            }
            break;
        case detail::ModuleDecision::New:
            if (initialBlocked) {
                ++result.blockedModules;
                if (result.firstBlockedNodeId.isEmpty())
                    result.firstBlockedNodeId = nodeId;
                if (result.blockedReason.isEmpty()) {
                    result.blockedReason = inspection.status == ReviewStore::InitialStatus::HistoryFull
                        ? QCoreApplication::translate("MainWindow", "Review history full. Use a new workspace.")
                        : inspection.status == ReviewStore::InitialStatus::PendingBatch
                            ? QCoreApplication::translate("MainWindow", "Candidate missing its review. Keep this workspace and use a new one.")
                            : QCoreApplication::translate("MainWindow", "Review unavailable or outdated");
                }
            } else {
                ++result.remainingModules;
            }
            break;
        case detail::ModuleDecision::Invalid:
            ++result.blockedModules;
            if (result.firstBlockedNodeId.isEmpty())
                result.firstBlockedNodeId = nodeId;
            if (result.blockedReason.isEmpty()) {
                result.blockedReason = inspection.status == ReviewStore::InitialStatus::HistoryFull
                    ? QCoreApplication::translate("MainWindow", "Review history full. Use a new workspace.")
                    : inspection.status == ReviewStore::InitialStatus::PendingBatch
                        ? QCoreApplication::translate("MainWindow", "Candidate missing its review. Keep this workspace and use a new one.")
                        : QCoreApplication::translate("MainWindow", "Review unavailable or outdated");
            }
            break;
        }
    }

    if (result.pendingModules > 0) {
        result.kind = WorkspaceKind::PendingReview;
        result.userDetail = QCoreApplication::translate("MainWindow", "%1 module(s) awaiting local review.").arg(result.pendingModules);
        result.technicalDetail = QStringLiteral("REVIEW_PENDING: %1 pending, %2 accepted, %3 total")
                                     .arg(result.pendingModules)
                                     .arg(result.acceptedModules)
                                     .arg(result.totalModules);
    } else if (result.acceptedModules == result.totalModules) {
        result.kind = WorkspaceKind::ReadyToBuild;
        result.userDetail = QCoreApplication::translate("MainWindow", "All %1 module(s) are accepted and ready to build.").arg(result.totalModules);
    } else if (result.blockedModules > 0) {
        result.kind = WorkspaceKind::ReviewBlocked;
        result.userDetail = result.blockedReason.isEmpty()
            ? QCoreApplication::translate("MainWindow", "This workspace cannot generate the remaining module(s).")
            : result.blockedReason;
        result.technicalDetail = QStringLiteral("REVIEW_BLOCKED: %1 blocked, %2 accepted, %3 rejected, %4 remaining")
                                     .arg(result.blockedModules)
                                     .arg(result.acceptedModules)
                                     .arg(result.rejectedModules)
                                     .arg(result.remainingModules);
    } else {
        result.kind = WorkspaceKind::IncompleteModules;
        if (result.rejectedModules > 0) {
            result.userDetail = QCoreApplication::translate("MainWindow", "%1/%2 modules accepted; %3 rejected or remaining.")
                                    .arg(result.acceptedModules)
                                    .arg(result.totalModules)
                                    .arg(result.remainingModules);
            result.technicalDetail = QStringLiteral("REVIEW_REJECTED: %1 accepted, %2 rejected, %3 remaining")
                                         .arg(result.acceptedModules)
                                         .arg(result.rejectedModules)
                                         .arg(result.remainingModules);
        } else {
            result.userDetail = QCoreApplication::translate("MainWindow", "%1/%2 modules accepted; %3 remaining to generate.")
                                    .arg(result.acceptedModules)
                                    .arg(result.totalModules)
                                    .arg(result.remainingModules);
        }
    }
    return result;
}

inline Result evaluate(const Input &in)
{
    Result out;

    if (in.runtimeRunning) {
        out.phase = Phase::RunningApp;
        out.statusText = QCoreApplication::translate("MainWindow", "Generated application running");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Stop the running app before rebuilding");
        out.nextStepTooltip = out.nextStepLabel;
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (in.building) {
        out.phase = Phase::Building;
        out.statusText = QCoreApplication::translate("MainWindow", "Building project…");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Follow the build log in Output settings");
        out.nextStepTooltip = out.nextStepLabel;
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (in.reviewing) {
        out.phase = Phase::Reviewing;
        out.statusText = QCoreApplication::translate("MainWindow", "Reviewing candidates");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Review the changes before accepting");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(out.nextStepLabel, in.writable);
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (in.generating) {
        out.phase = Phase::Generating;
        out.statusText = QCoreApplication::translate("MainWindow", "Generating");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Wait for the response or cancel generation");
        out.nextStepTooltip = out.nextStepLabel;
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (in.uncertain) {
        out.phase = Phase::UncertainSave;
        out.statusText = QCoreApplication::translate("MainWindow", "Reload required before generating");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Reopen the project to verify the saved files");
        out.nextStepTooltip = out.nextStepLabel;
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (in.compiling) {
        out.phase = Phase::Checking;
        out.statusText = QCoreApplication::translate("MainWindow", "Checking generation capability…");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Checking the blueprint…");
        out.nextStepTooltip = QCoreApplication::translate("MainWindow", "Running a local blueprint check (no AI request or build).");
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (in.semanticModified) {
        out.phase = Phase::UnsavedChanges;
        out.statusText = QCoreApplication::translate("MainWindow", "Save changes before generating");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Save and check (F5)");
        out.nextStepTooltip = QCoreApplication::translate("MainWindow", "Press F5 to save and run a local blueprint check (no AI request, build, or run).");
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (!in.compiledReady) {
        if (in.checkFailed && !in.compileHint.isEmpty()) {
            out.phase = Phase::CheckFailed;
            out.statusText = QCoreApplication::translate("MainWindow", "Generation unavailable");
            // Keep statusTooltip strictly equal to compileHint for empty-blueprint / failed-check contract.
            out.statusTooltip = in.compileHint;
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Save and check (F5)");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(in.compileHint, in.writable);
            out.summaryNext = in.compileHint;
            out.technicalDetail = in.compileTechnicalDetail;
            return out;
        }
        out.phase = Phase::UnsavedChanges;
        out.statusText = in.writable ? QCoreApplication::translate("MainWindow", "Generation unavailable")
                                     : QCoreApplication::translate("MainWindow", "Read-only · Generation unavailable");
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Save and check (F5)");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            QCoreApplication::translate("MainWindow", "Press F5 to run a local blueprint check (no AI request, build, or run)."),
            in.writable);
        out.summaryNext = out.nextStepLabel;
        return out;
    }

    // Compiled ready!
    const auto withReadOnlyStatus = [&](const QString &status) {
        return in.writable ? status : QCoreApplication::translate("MainWindow", "Read-only · %1").arg(status);
    };

    if (in.exported) {
        out.phase = Phase::Exported;
        out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Exported"));
        out.nextStepLabel = in.canRun
            ? QCoreApplication::translate("MainWindow", "Export complete — open export folder or run the app")
            : QCoreApplication::translate("MainWindow", "Export complete — open the exported project folder");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            QCoreApplication::translate("MainWindow", "The standalone project has been exported. Open the export folder to build or share it independently."),
            in.writable);
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (in.canRun) {
        out.phase = Phase::ReadyToRun;
        out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Ready to run"));
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Run or export the project");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            QCoreApplication::translate("MainWindow", "Build succeeded. Run the generated application or export a standalone copy."),
            in.writable);
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (!in.runUnavailableReason.isEmpty() && in.requiresSingleConfigBuild) {
        out.phase = Phase::RunNeedsSingleConfig;
        out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Build finished (multi-config)"));
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Export, or rebuild with Ninja to run it here");
        out.nextStepTooltip = in.runUnavailableReason;
        out.summaryNext = out.nextStepLabel;
        return out;
    }
    if (!in.runUnavailableReason.isEmpty()) {
        out.phase = Phase::RunNeedsRebuild;
        out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Executable missing"));
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Rebuild the project to verify the executable");
        out.nextStepTooltip = in.runUnavailableReason;
        out.summaryNext = out.nextStepLabel;
        return out;
    }

    switch (in.workspace.kind) {
    case WorkspaceKind::EmptyPath:
        out.phase = Phase::WorkspaceMissing;
        out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Workspace not configured"));
        out.nextStepLabel = in.canRestoreOriginalWorkspace
            ? (in.restoreTargetVerified
                   ? QCoreApplication::translate("MainWindow", "Restore the original workspace or prepare output folders")
                   : QCoreApplication::translate("MainWindow", "Restore the original workspace folder or prepare output folders"))
            : QCoreApplication::translate("MainWindow", "Prepare output folders");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            in.canRestoreOriginalWorkspace
                ? (in.restoreTargetVerified
                       ? QCoreApplication::translate("MainWindow", "Workspace path is empty. Restore the original workspace to reuse existing files, or prepare output folders.")
                       : QCoreApplication::translate("MainWindow", "Workspace path is empty. Choose a workspace directory, restore the original workspace folder, or prepare output folders."))
                : QCoreApplication::translate("MainWindow", "Choose a workspace directory or use Prepare output folders before generating or building."),
            in.writable);
        out.summaryNext = out.nextStepLabel;
        out.technicalDetail = in.workspace.technicalDetail;
        break;

    case WorkspaceKind::InvalidPath:
        out.phase = Phase::WorkspaceInvalid;
        out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Workspace path invalid"));
        out.nextStepLabel = in.canRestoreOriginalWorkspace
            ? (in.restoreTargetVerified
                   ? QCoreApplication::translate("MainWindow", "Restore the original workspace or choose a valid folder")
                   : QCoreApplication::translate("MainWindow", "Restore the original workspace folder or choose a valid folder"))
            : QCoreApplication::translate("MainWindow", "Choose a valid workspace outside the blueprint project");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            in.canRestoreOriginalWorkspace
                ? (in.restoreTargetVerified
                       ? QCoreApplication::translate("MainWindow", "The selected workspace path is invalid. Restore the original workspace to reuse existing files, or pick a regular local directory outside the blueprint project.")
                       : QCoreApplication::translate("MainWindow", "The selected workspace path is invalid. Restore the original workspace folder, or pick a regular local directory outside the blueprint project."))
                : in.workspace.userDetail,
            in.writable);
        out.summaryNext = out.nextStepLabel;
        out.technicalDetail = in.workspace.technicalDetail;
        break;

    case WorkspaceKind::WrongWorkspace:
        out.phase = Phase::WorkspaceMismatch;
        out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Workspace does not match Blueprint"));
        out.nextStepLabel = in.canRestoreOriginalWorkspace
            ? (in.restoreTargetVerified
                   ? QCoreApplication::translate("MainWindow", "Restore the original workspace to reuse generated code, or pick an empty workspace")
                   : QCoreApplication::translate("MainWindow", "Restore the original workspace folder, or pick an empty workspace"))
            : QCoreApplication::translate("MainWindow", "Switch to the matching workspace, or choose an empty workspace");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            in.canRestoreOriginalWorkspace
                ? (in.restoreTargetVerified
                       ? QCoreApplication::translate("MainWindow", "This workspace does not match the current Blueprint. Restore the original workspace to reuse already generated code without paying again, or choose an empty folder.")
                       : QCoreApplication::translate("MainWindow", "This workspace does not match the current Blueprint. Switch back to this project's original workspace folder, or choose an empty folder."))
                : QCoreApplication::translate("MainWindow", "This workspace does not match the current Blueprint. Switch back to the workspace where code was already generated, or pick an empty folder."),
            in.writable);
        if (in.workspace.earlierBlueprint && !in.restoreTargetVerified)
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Blueprint changed — keep old source and prepare new output folders");
        if (!in.workspace.userDetail.isEmpty())
            out.nextStepTooltip.prepend(in.workspace.userDetail + QLatin1Char('\n'));
        out.summaryNext = out.nextStepLabel;
        out.technicalDetail = in.workspace.technicalDetail;
        break;

    case WorkspaceKind::ReviewBlocked:
        out.phase = Phase::ReviewBlocked;
        if (in.offline) {
            out.statusText = QCoreApplication::translate("MainWindow", "Offline example — AI generation disabled");
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Create a fresh example from the welcome screen");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                QCoreApplication::translate("MainWindow", "This example workspace contains files that cannot be reviewed. Create a fresh example to continue."),
                in.writable);
        } else {
            out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Workspace cannot generate blocked modules"));
            out.nextStepLabel = in.workspace.remainingModules > 0
                ? QCoreApplication::translate("MainWindow", "Open Generation plan for available modules (or a new workspace for blocked ones)")
                : QCoreApplication::translate("MainWindow", "Choose a new empty workspace for the blocked module(s)");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                in.workspace.remainingModules > 0
                    ? QCoreApplication::translate("MainWindow", "%1 accepted, %2 available to generate, %3 blocked: %4 Accepted code is reused; blocked modules need a new workspace.")
                          .arg(in.workspace.acceptedModules)
                          .arg(in.workspace.remainingModules)
                          .arg(in.workspace.blockedModules)
                          .arg(in.workspace.userDetail)
                    : QCoreApplication::translate("MainWindow", "%1 accepted, %2 blocked: %3 Accepted code is not regenerated; generate the blocked modules in a new empty workspace.")
                          .arg(in.workspace.acceptedModules)
                          .arg(in.workspace.blockedModules)
                          .arg(in.workspace.userDetail),
                in.writable);
            out.technicalDetail = in.workspace.technicalDetail;
        }
        out.summaryNext = out.nextStepLabel;
        break;

    case WorkspaceKind::PendingReview:
        out.phase = Phase::PendingReview;
        out.statusText = in.offline
            ? QCoreApplication::translate("MainWindow", "Offline example — AI generation disabled")
            : withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Pending review (%1)").arg(in.workspace.pendingModules));
        out.nextStepLabel = in.offline
            ? QCoreApplication::translate("MainWindow", "Review the example files, then build")
            : QCoreApplication::translate("MainWindow", "Resume review for pending modules (no new AI request)");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            in.offline
                ? QCoreApplication::translate("MainWindow", "Offline example has %1 module(s) awaiting local review. Review and accept each file, then build (no AI request).").arg(in.workspace.pendingModules)
                : QCoreApplication::translate("MainWindow", "%1 module(s) already have generated candidates awaiting review. Resume review locally without sending a new AI request.").arg(in.workspace.pendingModules),
            in.writable);
        out.summaryNext = out.nextStepLabel;
        out.technicalDetail = in.workspace.technicalDetail;
        break;

    case WorkspaceKind::ReadyToBuild:
        out.phase = Phase::ReadyToBuild;
        out.statusText = in.offline
            ? QCoreApplication::translate("MainWindow", "Offline example — ready to build")
            : withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Ready to build"));
        out.nextStepLabel = QCoreApplication::translate("MainWindow", "Build the project (generated code is already ready)");
        out.nextStepTooltip = detail::appendReadOnlyGuidance(
            in.hasAiModules
                ? QCoreApplication::translate("MainWindow", "All %1 module(s) are accepted in this workspace. Build, run, or export without regenerating.").arg(in.workspace.totalModules)
                : QCoreApplication::translate("MainWindow", "Local project files are ready in this workspace. Build, run, or export without AI requests."),
            in.writable);
        out.summaryNext = out.nextStepLabel;
        break;

    case WorkspaceKind::NotGenerated:
        if (in.offline) {
            out.phase = Phase::OfflineExample;
            out.statusText = QCoreApplication::translate("MainWindow", "Offline example — AI generation disabled");
            out.nextStepLabel = in.canRestoreOriginalWorkspace
                ? QCoreApplication::translate("MainWindow", "Restore the original example workspace")
                : QCoreApplication::translate("MainWindow", "Review the example files, then build");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                QCoreApplication::translate("MainWindow", "The offline example workspace has no generated files yet. Restore the original example workspace or create a fresh example."),
                in.writable);
        } else if (!in.hasAiModules) {
            out.phase = Phase::LocalScaffoldNeeded;
            out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "Ready for local project (no AI needed)"));
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Create local project in Generation plan (no AI needed)");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                QCoreApplication::translate("MainWindow", "This blueprint has no AI modules. Open Generation plan to create local project files without configuring AI, then build."),
                in.writable);
        } else if (in.aiConfig.state == AiConfigState::MissingCredential
                   || in.aiConfig.state == AiConfigState::InvalidSettings) {
            out.phase = Phase::AiSetupRequired;
            out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "AI not configured"));
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Configure AI Settings (or try the offline example)");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(in.aiConfig.userDetail, in.writable);
            out.technicalDetail = in.aiConfig.technicalDetail;
        } else {
            out.phase = Phase::IncompleteModules;
            out.statusText = withReadOnlyStatus(
                in.runtimeGeneratableSelected
                    ? QCoreApplication::translate("MainWindow", "Ready to generate")
                    : QCoreApplication::translate("MainWindow", "Blueprint ready — select a LogicModule or UiPage node"));
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Open Generation plan to generate source code");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                QCoreApplication::translate("MainWindow", "Blueprint check passed. Open Generation plan to generate %1 module(s), review them, then build.")
                    .arg(in.workspace.totalModules),
                in.writable);
        }
        out.summaryNext = out.nextStepLabel;
        break;

    case WorkspaceKind::IncompleteModules:
        if (in.offline) {
            out.phase = Phase::OfflineExample;
            out.statusText = QCoreApplication::translate("MainWindow", "Offline example — AI generation disabled");
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Review the example files, then build");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                QCoreApplication::translate("MainWindow", "Some offline example modules are not accepted yet. Review the example files or create a fresh example."),
                in.writable);
        } else if (in.aiConfig.state == AiConfigState::MissingCredential
                   || in.aiConfig.state == AiConfigState::InvalidSettings) {
            out.phase = Phase::AiSetupRequired;
            out.statusText = withReadOnlyStatus(QCoreApplication::translate("MainWindow", "AI not configured"));
            out.nextStepLabel = QCoreApplication::translate("MainWindow", "Configure AI Settings to generate remaining modules");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                QCoreApplication::translate("MainWindow", "%1/%2 modules accepted. %3 Only unfinished modules need AI; accepted code is reused.")
                    .arg(in.workspace.acceptedModules)
                    .arg(in.workspace.totalModules)
                    .arg(in.aiConfig.userDetail),
                in.writable);
            out.technicalDetail = in.aiConfig.technicalDetail;
        } else {
            out.phase = Phase::IncompleteModules;
            out.statusText = withReadOnlyStatus(
                QCoreApplication::translate("MainWindow", "%1/%2 modules accepted")
                    .arg(in.workspace.acceptedModules)
                    .arg(in.workspace.totalModules));
            out.nextStepLabel = in.workspace.rejectedModules > 0
                ? QCoreApplication::translate("MainWindow", "Open Generation plan to retry rejected or remaining modules")
                : QCoreApplication::translate("MainWindow", "Open Generation plan to generate remaining modules");
            out.nextStepTooltip = detail::appendReadOnlyGuidance(
                QCoreApplication::translate("MainWindow", "%1/%2 modules accepted (%3 remaining). Open Generation plan to generate only unfinished modules while reusing accepted code.")
                    .arg(in.workspace.acceptedModules)
                    .arg(in.workspace.totalModules)
                    .arg(in.workspace.remainingModules),
                in.writable);
            out.technicalDetail = in.workspace.technicalDetail;
        }
        out.summaryNext = out.nextStepLabel;
        break;
    }

    if (!out.technicalDetail.isEmpty()) {
        out.statusTooltip = out.nextStepTooltip.isEmpty()
            ? out.technicalDetail
            : (out.nextStepTooltip + QLatin1Char('\n') + out.technicalDetail);
    } else if (!out.nextStepTooltip.isEmpty()) {
        out.statusTooltip = out.nextStepTooltip;
    }
    return out;
}

} // namespace WorkflowGuidance
