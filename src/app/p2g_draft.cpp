#include "app/p2g_draft.h"

#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "app/editor_chrome.h"
#include "generation/workspace_io.h"

#include <QFile>
#include <QJsonDocument>
#include <QProgressDialog>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace {
QJsonObject checkedDocument(const QJsonObject &reply)
{
    const auto read = reply["readResult"].toObject();
    if (read["status"] != "read" || read["semanticValid"] != true) return {};
    const auto source = read["sourceText"].toString().toUtf8();
    const auto document = QJsonDocument::fromJson(source).object();
    return document == read["document"].toObject() ? document : QJsonObject{};
}
}

P2GDraft::P2GDraft(BlueprintSuggestionContext context, QString prompt, bool useAi, QWidget *window)
    : QObject(window), m_window(window), m_context(std::move(context)),
      m_prompt(std::move(prompt)), m_useAi(useAi)
{
}

QString P2GDraft::targetId() const
{
    return QStringLiteral("org.blueprint.qt/widgets");
}

QString P2GDraft::suggestParentDirectory()
{
    QStringList parents;
    for (const auto &recent : EditorChrome::recentDirectories()) {
        const auto root = ProjectPaths::managedRoot(recent);
        parents << QFileInfo(root.isEmpty() ? recent : root).absolutePath();
    }
    parents << QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const auto unused = QUuid::createUuid().toString(QUuid::Id128);
    for (const auto &parent : parents)
        if (ProjectPaths::check(parent, unused).isEmpty()) return parent;
    return {};
}

void P2GDraft::start()
{
    QFile bundle(BlueprintV2ProjectDialog::pipelineBundlePath());
    if (bundle.open(QIODevice::ReadOnly))
        m_context.registry = QJsonDocument::fromJson(bundle.readAll()).object();
    if (m_context.registry["trustedLocks"].toArray().isEmpty()
        || m_context.registry["descriptors"].toArray().isEmpty()) {
        emit finished(false, tr("The built-in Qt Widgets library is unavailable."));
        return;
    }
    // Use the same creator as a normal new project. The temporary file only
    // contains the empty baseline. No prompt or generated edits go to disk.
    const auto temp = std::make_shared<QTemporaryDir>();
    if (!temp->isValid()) {
        emit finished(false, tr("Cannot create a temporary folder for the preview."));
        return;
    }
    auto *progress = new QProgressDialog(tr("Preparing a blank blueprint…"), tr("Cancel"), 0, 0, m_window);
    progress->setObjectName("homeDraftProgress");
    progress->setWindowTitle(tr("Blueprint preview"));
    progress->setWindowModality(Qt::WindowModal);

    // Cancellation immediately releases the home UI. Retain the isolated
    // directory until the reader has actually finished its create operation.
    auto *reader = new BlueprintV2Reader(m_window);
    reader->setConfiguration(m_context.node, m_context.entry, m_context.timeoutMs);
    connect(reader, &BlueprintV2Reader::finished, reader, [reader, temp] { reader->deleteLater(); });
    connect(progress, &QProgressDialog::canceled, this, [this, progress, reader] {
        reader->disconnect(this);
        reader->cancel();
        progress->deleteLater();
        emit finished(false, {});
    });
    connect(reader, &BlueprintV2Reader::finished, this,
            [this, wait = QPointer(progress)](const QJsonObject &reply, const QString &error,
                                              BlueprintV2TransportOutcome outcome) {
        if (!wait || wait->wasCanceled() || !wait->isVisible()) {
            if (wait) wait->deleteLater();
            emit finished(false, {});
            return;
        }
        wait->reset();
        wait->deleteLater();
        if (outcome == BlueprintV2TransportOutcome::Unknown) {
            // A dispatched create error starts with the reader's save recovery
            // advice. Only its diagnostic applies to this disposable baseline.
            const auto detail = error.mid(error.indexOf(QLatin1Char('\n')) + 1).trimmed();
            emit finished(false, tr("Could not prepare the temporary blueprint. Try previewing again. %1")
                                     .arg(detail).trimmed());
            return;
        }
        const auto result = reply["result"].toObject();
        const auto document = checkedDocument(reply);
        const auto source = reply["readResult"].toObject()["sourceText"].toString().toUtf8();
        // The reader orders project locks by plugin ID. The embedded library
        // lists its target first, so compare every lock irrespective of order.
        const auto locks = document["pluginLocks"].toArray();
        const auto trusted = m_context.registry["trustedLocks"].toArray();
        if (outcome != BlueprintV2TransportOutcome::Reply || !error.isEmpty()
            || result["status"] != "loaded" || reply["writable"] != true
            || document.isEmpty() || !document["nodes"].toArray().isEmpty()
            || !std::is_permutation(locks.cbegin(), locks.cend(), trusted.cbegin(), trusted.cend())
            || WorkspaceIo::sha256(source) != result["sha256"].toString()) {
            const QString detail = error.isEmpty() ? result["message"].toString() : error;
            emit finished(false, tr("Cannot prepare the blueprint preview. %1").arg(detail).trimmed());
            return;
        }
        showSuggestion(reply);
    });
    progress->open();
    reader->createProject(temp->path(), "home-draft", "Blueprint", targetId(), m_context.registry);
}

void P2GDraft::showSuggestion(const QJsonObject &baseline)
{
    if (!m_context.stillCurrent()) {
        emit finished(false, {});
        return;
    }
    m_context.baseline = baseline;
    m_context.accepted = baseline;
    auto *dialog = new BlueprintSuggestionDialog(m_context, m_window);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::finished, this, [this, dialog](int result) {
        m_prompt = dialog->prompt();
        m_useAi = dialog->useAi();
        if (result != QDialog::Accepted || !m_context.stillCurrent()) {
            emit finished(false, {});
            return;
        }
        m_preview = checkedDocument(dialog->verifiedPreview());
        m_edits = dialog->editsFromBaseline();
        m_summary = dialog->summary();
        if (m_preview["nodes"].toArray().isEmpty() || m_edits.isEmpty()) {
            emit finished(false, tr("The preview is out of date. Preview the description again."));
            return;
        }
        chooseLocation();
    });
    dialog->startRequest(m_prompt, m_useAi, true);
    dialog->open();
}

void P2GDraft::chooseLocation()
{
    auto *dialog = new BlueprintV2ProjectDialog(m_window);
    dialog->setConfiguration(m_context.node, m_context.entry);
    dialog->setDirectory(suggestParentDirectory());
    connect(dialog, &QDialog::finished, this, [this, dialog](int result) {
        if (result != QDialog::Accepted || !m_context.stillCurrent()) {
            dialog->deleteLater();
            emit finished(false, {});
            return;
        }
        QString error;
        auto paths = std::make_unique<ProjectPaths>();
        if (dialog->registry() != m_context.registry || dialog->targetId() != targetId()) {
            error = tr("Choose the built-in Qt Widgets library used for this preview.");
        } else if (paths->create(dialog->directory(), dialog->folderName(), &error)) {
            m_projectId = dialog->projectId();
            m_projectName = dialog->projectName();
            m_directoryKey = ProjectPaths::directoryKey(paths->blueprint());
            if (!m_directoryKey.isEmpty()) {
                m_paths = std::move(paths);
                dialog->deleteLater();
                emit finished(true, {});
                return;
            }
            error = tr("Cannot verify the new project folder. Choose another location.");
        }
        dialog->showCreationError(error);
        QTimer::singleShot(0, dialog, &QDialog::open);
    });
    dialog->open();
}

bool P2GDraft::matchesDocument(const QJsonObject &reply, const QJsonObject &original) const
{
    // Only the identity entered after confirmation can differ. Compare all
    // node, port, edge, unit and lock fields, including manual corrections.
    auto expected = original;
    expected["projectId"] = m_projectId;
    expected["projectName"] = m_projectName;
    return !original.isEmpty() && checkedDocument(reply) == expected;
}

bool P2GDraft::matchesProject(const QString &directory, const QJsonObject &baseline,
                             const QJsonObject &registry) const
{
    if (m_directoryKey.isEmpty() || ProjectPaths::directoryKey(directory) != m_directoryKey
        || registry != m_context.registry || baseline["writable"] != true
        || !matchesDocument(baseline, m_context.baseline["readResult"].toObject()["document"].toObject()))
        return false;
    std::optional<QByteArray> bytes;
    return WorkspaceIo::read(directory, "blueprint.json", bytes, nullptr, 8 * 1024 * 1024)
        && bytes && *bytes == baseline["readResult"].toObject()["sourceText"].toString().toUtf8()
        && WorkspaceIo::sha256(*bytes) == baseline["result"].toObject()["sha256"].toString();
}

bool P2GDraft::matchesPreview(const QJsonObject &reply) const
{
    return reply["result"].toObject()["status"] == "prepared" && matchesDocument(reply, m_preview);
}
