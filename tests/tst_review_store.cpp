#include "blueprint/blueprint_document.h"
#include "blueprint/blueprint_validator.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>
#include <QtTest>

#include <optional>

namespace {

BlueprintDocument blueprint()
{
    BlueprintDocument d;
    d.projectId = "project";
    d.projectName = "class";
    d.target = "qt6-widgets-cpp17-cmake";
    for (auto pair : {qMakePair("start", NodeType::Start), qMakePair("page", NodeType::UiPage),
                      qMakePair("logic", NodeType::LogicModule), qMakePair("decision", NodeType::Decision),
                      qMakePair("end", NodeType::End), qMakePair("end2", NodeType::End)}) {
        BlueprintNode n;
        n.id = pair.first;
        n.type = pair.second;
        n.name = "name\";#include <evil>";
        n.description = "A complete node contract";
        n.inputs = {{"some port", "}; invalid arbitrary type\n#error injected", "description"}};
        d.nodes.append(n);
    }
    d.edges = {{"a", "start", "page", {}}, {"b", "page", "logic", {}}, {"c", "logic", "decision", {}},
               {"d", "decision", "end", "true"}, {"e", "decision", "end2", "false"}};
    return d;
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

const QString nodeId = QStringLiteral("logic");
const QString candidatePath = QStringLiteral("src/modules/logic/implementation/worker.cpp");
const QByteArray originalContent = "// line1\n// line2\n// line3\n";

GenerationResult result(const QString &content, const QString &path = candidatePath)
{
    return {nodeId, QStringLiteral("Generated module"), {{path, {}, content}}};
}

bool scaffold(const QString &workspace)
{
    QString error;
    const bool ok = ProjectScaffolder::create(blueprint(), workspace, &error);
    if (!ok) qWarning("scaffold failed: %s", qPrintable(error));
    return ok;
}

bool persist(const QString &workspace, const QString &generationId, const GenerationResult &value)
{
    QString error;
    const bool ok = GenerationService::persistCandidate(workspace, generationId, value,
                                                        QStringLiteral("offline-model"),
                                                        QStringLiteral("prompt"), &error);
    if (!ok) qWarning("persist failed: %s", qPrintable(error));
    return ok;
}

QString metadataPath(const QString &workspace)
{
    return QDir(workspace).filePath("reviews/" + nodeId + ".json");
}

QString candidateFile(const QString &workspace, const QString &generationId)
{
    return QDir(workspace).filePath("candidates/" + generationId + '/' + nodeId + '/' + candidatePath);
}

QString formalFile(const QString &workspace)
{
    return QDir(workspace).filePath("generated-project/" + candidatePath);
}

ReviewAnchor anchorFor(const ReviewSession &session, int firstLine = 1, int lastLine = 1)
{
    ReviewAnchor anchor;
    anchor.generationId = session.versions.last().generationId;
    anchor.relativePath = candidatePath;
    for (const ReviewFile &file : session.versions.last().files)
        if (file.relativePath == candidatePath) anchor.candidateSha256 = file.candidateSha256;
    anchor.firstLine = firstLine;
    anchor.lastLine = lastLine;
    return anchor;
}

ReviewFile findFile(const ReviewSession &session, const QString &path)
{
    for (const ReviewFile &file : session.versions.last().files)
        if (file.relativePath == path) return file;
    return {};
}

bool rewriteCandidateSha(const QString &workspace, const QString &generationId, const QString &path,
                         const QString &sha)
{
    const QString file = metadataPath(workspace);
    QJsonDocument document = QJsonDocument::fromJson(readFile(file));
    if (!document.isObject()) return false;
    QJsonObject root = document.object();
    QJsonArray lineages = root.value("lineages").toArray();
    for (int li = 0; li < lineages.size(); ++li) {
        QJsonObject lineage = lineages.at(li).toObject();
        QJsonArray versions = lineage.value("versions").toArray();
        for (int vi = 0; vi < versions.size(); ++vi) {
            QJsonObject version = versions.at(vi).toObject();
            if (version.value("generationId").toString() != generationId) continue;
            QJsonArray files = version.value("files").toArray();
            for (int fi = 0; fi < files.size(); ++fi) {
                QJsonObject record = files.at(fi).toObject();
                if (record.value("relativePath").toString() != path) continue;
                record["candidateSha256"] = sha;
                files[fi] = record;
                version["files"] = files;
                versions[vi] = version;
                lineage["versions"] = versions;
                lineages[li] = lineage;
                root["lineages"] = lineages;
                return writeFile(file, QJsonDocument(root).toJson(QJsonDocument::Indented));
            }
        }
    }
    return false;
}

} // namespace

class ReviewStoreTest : public QObject
{
    Q_OBJECT
private slots:
    void absentLoadLatestReturnsNulloptWithEmptyError()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        QString error = QStringLiteral("sentinel");
        const auto session = ReviewStore::loadLatest(dir.path(), nodeId, &error);
        QVERIFY(!session.has_value());
        QVERIFY(error.isEmpty());
    }

    void initialStatusTracksUnlinkedBatchesWithoutBlockingHistory()
    {
        using Status = ReviewStore::InitialStatus;
        QTemporaryDir dir;
        QString error = QStringLiteral("sentinel");
        ReviewStore::InitialRevision revision;
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId, &error, &revision), Status::Ready);
        QVERIFY(revision == ReviewStore::InitialRevision{});
        QVERIFY(error.isEmpty());
        QVERIFY(QDir(dir.path()).isEmpty());
        QVERIFY(scaffold(dir.path()));
        const auto value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "first", value));
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::PendingBatch);
        QCOMPARE(ReviewStore::initialStatus(dir.path(), "page"), Status::Ready);
        auto first = ReviewStore::openInitial(dir.path(), "first", value, "identity", &error);
        QVERIFY2(first, qPrintable(error));
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::Ready);
        QVERIFY(ReviewStore::submit(dir.path(), *first, &error));
        QVERIFY(persist(dir.path(), "second", value));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *first, "second", value, &error));
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::Ready);
        QVERIFY(GenerationService::cancelCandidate(dir.path(), "second", nodeId));
        QVERIFY(persist(dir.path(), "unlinked", value));
        const auto before = readFile(metadataPath(dir.path()));
        QJsonObject manifest;
        QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
        const auto inspection = ReviewStore::inspectInitial(dir.path(), nodeId, manifest, &error);
        QVERIFY2(inspection.session, qPrintable(error));
        QCOMPARE(inspection.session->versions.last().generationId, QStringLiteral("second"));
        QCOMPARE(inspection.status, Status::PendingBatch);
        QVERIFY(error.isEmpty());
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::PendingBatch);
        QCOMPARE(readFile(metadataPath(dir.path())), before);
        QVERIFY(GenerationService::cancelCandidate(dir.path(), "unlinked", nodeId));
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::Ready);
    }

    void fullHistoryStillAllowsExistingReviewAndRegeneration()
    {
        using Status = ReviewStore::InitialStatus;
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const auto value = result(QString::fromUtf8(originalContent));
        QString error;
        for (int index = 1; index <= 16; ++index) {
            const auto id = QStringLiteral("generation_%1").arg(index);
            QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::Ready);
            QVERIFY(persist(dir.path(), id, value));
            QVERIFY(ReviewStore::openInitial(dir.path(), id, value, "identity", &error));
            if (index < 16) QVERIFY(GenerationService::cancelCandidate(dir.path(), id, nodeId));
        }
        const auto before = readFile(metadataPath(dir.path()));
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId, &error), Status::HistoryFull);
        QCOMPARE(readFile(metadataPath(dir.path())), before);
        QCOMPARE(ReviewStore::initialStatus(dir.path(), "page"), Status::Ready);
        QJsonObject manifest;
        QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
        auto inspection = ReviewStore::inspectInitial(dir.path(), nodeId, manifest, &error);
        auto &latest = inspection.session;
        const auto &revision = inspection.revision;
        QVERIFY2(latest, qPrintable(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(inspection.status, Status::HistoryFull);
        QCOMPARE(revision.reviewId, latest->id);
        QCOMPARE(revision.generationId, latest->versions.last().generationId);
        QCOMPARE(revision.revision, latest->revision);
        QCOMPARE(revision.batch.value("state").toString(), QStringLiteral("active"));
        QVERIFY(ReviewStore::submit(dir.path(), *latest, &error));
        QVERIFY(persist(dir.path(), "revision", value));
        QVERIFY(ReviewStore::appendVersion(dir.path(), *latest, "revision", value, &error));
        QCOMPARE(latest->versions.size(), 2);
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::HistoryFull);
        QVERIFY(persist(dir.path(), "orphan", value));
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId), Status::PendingBatch);
    }

    void openInitialPersistsAndReloads()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        const auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                      QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QCOMPARE(session->revision, qint64(1));
        QCOMPARE(session->versions.size(), 1);
        QCOMPARE(session->versions.first().generationId, QStringLiteral("generation_1"));
        QCOMPARE(session->versions.first().files.first().candidateSha256,
                 WorkspaceIo::sha256(originalContent));
        QVERIFY(QFileInfo::exists(metadataPath(dir.path())));

        const auto reloaded = ReviewStore::loadLatest(dir.path(), nodeId, &error);
        QVERIFY2(reloaded.has_value(), qPrintable(error));
        QCOMPARE(reloaded->revision, session->revision);
        QCOMPARE(reloaded->id, session->id);
        QCOMPARE(reloaded->versions.size(), 1);
        QCOMPARE(reloaded->versions.first().files.first().relativePath, candidatePath);
        QCOMPARE(reloaded->versions.first().files.first().candidateSha256,
                 WorkspaceIo::sha256(originalContent));
    }

    void longSummariesSurviveReloadAndRegeneration()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        // Persistence revalidates the complete UTF-8 response, including the summary.
        auto first = result(QString::fromUtf8(originalContent));
        first.summary = QString(65537, QLatin1Char('s'));
        QVERIFY(persist(dir.path(), "first", first));
        QString error;
        QVERIFY2(ReviewStore::openInitial(dir.path(), "first", first, "identity", &error),
                 qPrintable(error));
        auto session = ReviewStore::loadLatest(dir.path(), nodeId, &error);
        QVERIFY2(session, qPrintable(error));
        QCOMPARE(session->versions.first().summary, first.summary);
        QVERIFY2(ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          "keep this comment", {}, &error), qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));

        auto second = result(QStringLiteral("// revised\n"));
        second.summary = QString(65537, QChar(0x4e00));
        QVERIFY(persist(dir.path(), "second", second));
        QVERIFY2(ReviewStore::appendVersion(dir.path(), *session, "second", second, &error),
                 qPrintable(error));
        const auto metadata = readFile(metadataPath(dir.path()));
        const auto reloaded = ReviewStore::loadLatest(dir.path(), nodeId, &error);
        QVERIFY2(reloaded, qPrintable(error));
        QCOMPARE(reloaded->versions.size(), 2);
        QCOMPARE(reloaded->versions.first().summary, first.summary);
        QCOMPARE(reloaded->versions.last().summary, second.summary);
        QCOMPARE(reloaded->comments.size(), 1);
        QCOMPARE(reloaded->comments.first().text, QStringLiteral("keep this comment"));
        QCOMPARE(readFile(candidateFile(dir.path(), "first")), originalContent);
        QCOMPARE(readFile(metadataPath(dir.path())), metadata);
    }

    void openInitialDerivesFromManifestNotResult()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult persisted = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", persisted));
        // A forged result with matching paths but different bytes must not change anything:
        // paths and digests are derived exclusively from the manifest and on-disk bytes.
        const GenerationResult forged = result(QStringLiteral("// forged\n"));
        QString error;
        const auto session = ReviewStore::openInitial(dir.path(), "generation_1", forged,
                                                      QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QCOMPARE(session->versions.first().files.first().candidateSha256,
                 WorkspaceIo::sha256(originalContent));
        const auto bytes = ReviewStore::readCandidate(dir.path(), nodeId, "generation_1",
                                                      session->versions.first().files.first(), &error);
        QVERIFY2(bytes.has_value(), qPrintable(error));
        QCOMPARE(*bytes, originalContent);
    }

    void openInitialRejectsMismatchedCandidateBytes()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QVERIFY(writeFile(candidateFile(dir.path(), "generation_1"), "tampered"));
        QString error;
        const auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                      QStringLiteral("identity"), &error);
        QVERIFY(!session.has_value());
        QVERIFY(!error.isEmpty());
    }

    void staleSessionIsRejected()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        QString error;
        const auto opened = [&]() -> std::optional<ReviewSession> {
            const GenerationResult value = result(QString::fromUtf8(originalContent));
            if (!persist(dir.path(), "generation_1", value)) return std::nullopt;
            return ReviewStore::openInitial(dir.path(), "generation_1", value,
                                            QStringLiteral("identity"), &error);
        }();
        QVERIFY2(opened.has_value(), qPrintable(error));
        ReviewSession stale = *opened;
        ReviewSession fresh = *opened;
        QVERIFY2(ReviewStore::saveComment(dir.path(), fresh, anchorFor(fresh), QStringLiteral("one"),
                                          QStringLiteral("comment_1"), &error), qPrintable(error));
        QVERIFY(!ReviewStore::saveComment(dir.path(), stale, anchorFor(stale), QStringLiteral("stale"),
                                          QStringLiteral("comment_2"), &error));
        QVERIFY(!error.isEmpty());
    }

    void appendVersionChainsParentAndSupersedes()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        const GenerationResult second = result(QStringLiteral("// regenerated\n"));
        QVERIFY(persist(dir.path(), "generation_2", second));
        QVERIFY2(ReviewStore::appendVersion(dir.path(), *session, "generation_2", second, &error),
                 qPrintable(error));
        QCOMPARE(session->versions.size(), 2);
        QCOMPARE(session->versions.last().parentGenerationId, QStringLiteral("generation_1"));
        QVERIFY(!ReviewStore::canApply(dir.path(), nodeId, "generation_1", &error));
        QVERIFY(ReviewStore::canApply(dir.path(), nodeId, "generation_2", &error));
    }

    void appendVersionRequiresCommittedSubmission()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        const GenerationResult second = result(QStringLiteral("// regenerated\n"));
        QVERIFY(persist(dir.path(), "generation_2", second));
        QVERIFY(!ReviewStore::appendVersion(dir.path(), *session, "generation_2", second, &error));
        QVERIFY(!error.isEmpty());
    }

    void appendVersionRejectsResolvedPredecessor()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        const GenerationResult second = result(QStringLiteral("// regenerated\n"));
        QVERIFY(persist(dir.path(), "generation_2", second));
        QVERIFY(GenerationService::rejectCandidate(dir.path(), "generation_1", nodeId, candidatePath, &error));
        QVERIFY(!ReviewStore::appendVersion(dir.path(), *session, "generation_2", second, &error));
        QVERIFY(!error.isEmpty());
    }

    void appendVersionRejectsDroppedPredecessorPath()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        const GenerationResult second = result(QStringLiteral("// other\n"),
                                               QStringLiteral("src/modules/logic/implementation/other.cpp"));
        QVERIFY(persist(dir.path(), "generation_2", second));
        QVERIFY(!ReviewStore::appendVersion(dir.path(), *session, "generation_2", second, &error));
        QVERIFY(!error.isEmpty());
    }

    void appendVersionRejectsSilentRebase()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        // An external edit lands in the formal file after the draft was submitted.
        QVERIFY(writeFile(formalFile(dir.path()), "external edit"));
        const GenerationResult second = result(QStringLiteral("// regenerated\n"));
        QVERIFY(persist(dir.path(), "generation_2", second));
        QVERIFY(!ReviewStore::appendVersion(dir.path(), *session, "generation_2", second, &error));
        QVERIFY(!error.isEmpty());
    }

    void decidedFileBlocksLateFeedback()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const QString other = QStringLiteral("tests/logic/helper.cpp");
        auto value = result(QString::fromUtf8(originalContent));
        value.files.append(GeneratedFile{other, {}, QStringLiteral("// helper")});
        QVERIFY(persist(dir.path(), "first", value));
        auto session = ReviewStore::openInitial(dir.path(), "first", value, "identity");
        QVERIFY(session);
        // Another window resolves a different file before the author saves.
        QVERIFY(GenerationService::rejectCandidate(dir.path(), "first", nodeId, other));
        const auto before = readFile(metadataPath(dir.path()));
        QVERIFY(!ReviewStore::saveComment(dir.path(), *session, anchorFor(*session), "too late"));
        QVERIFY(!ReviewStore::submit(dir.path(), *session));
        QCOMPARE(readFile(metadataPath(dir.path())), before);
        auto preview = GenerationService::previewCandidate(dir.path(), "first", nodeId, candidatePath);
        QVERIFY(preview);
        QVERIFY(GenerationService::acceptCandidate(dir.path(), *preview));
    }

    void submitRejectsChangedBaseline()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY(writeFile(formalFile(dir.path()), "external edit"));
        QVERIFY(!ReviewStore::submit(dir.path(), *session, &error));
        QVERIFY(!error.isEmpty());
    }

    void submitRejectsEmptyDraft()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult empty = result(QString());
        QVERIFY(persist(dir.path(), "generation_1", empty));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", empty,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY(!ReviewStore::submit(dir.path(), *session, &error));
        QVERIFY(!error.isEmpty());
    }

    void commentLineRangeValidation()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const QByteArray crlf = QStringLiteral("// first\r\n// 日本語\r\n// third").toUtf8();
        const GenerationResult value = result(QString::fromUtf8(crlf));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::saveComment(dir.path(), *session,
                                          anchorFor(*session, 1, 3),
                                          QStringLiteral("日本語のコメント"),
                                          QStringLiteral("comment_ok"), &error), qPrintable(error));
        QVERIFY(!ReviewStore::saveComment(dir.path(), *session, anchorFor(*session, 1, 4),
                                          QStringLiteral("out of range"), QStringLiteral("comment_bad1"), &error));
        QVERIFY(!ReviewStore::saveComment(dir.path(), *session, anchorFor(*session, 0, 1),
                                          QStringLiteral("zero line"), QStringLiteral("comment_bad2"), &error));
        QVERIFY(!ReviewStore::saveComment(dir.path(), *session, anchorFor(*session, 3, 2),
                                          QStringLiteral("reversed"), QStringLiteral("comment_bad3"), &error));
    }

    void commentRejectsInvalidUtf8Candidate()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        const QByteArray invalid("\xFF\xFE\x80", 3);
        QVERIFY(rewriteCandidateSha(dir.path(), "generation_1", candidatePath, WorkspaceIo::sha256(invalid)));
        QVERIFY(writeFile(candidateFile(dir.path(), "generation_1"), invalid));
        auto reloaded = ReviewStore::loadLatest(dir.path(), nodeId, &error);
        QVERIFY2(reloaded.has_value(), qPrintable(error));
        ReviewAnchor anchor = anchorFor(*reloaded, 1, 1);
        QCOMPARE(anchor.candidateSha256, WorkspaceIo::sha256(invalid));
        QVERIFY(!ReviewStore::saveComment(dir.path(), *reloaded, anchor, QStringLiteral("text"),
                                          QStringLiteral("comment_utf8"), &error));
        QVERIFY(!error.isEmpty());
    }

    void commentStaleAfterDigestOrBaselineChange()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        const ReviewAnchor anchor = anchorFor(*session);
        QVERIFY(ReviewStore::isCurrentAnchor(dir.path(), *session, anchor));
        QVERIFY(writeFile(candidateFile(dir.path(), "generation_1"), "tampered"));
        QVERIFY(!ReviewStore::isCurrentAnchor(dir.path(), *session, anchor));
        QVERIFY(writeFile(candidateFile(dir.path(), "generation_1"), originalContent));
        QVERIFY(ReviewStore::isCurrentAnchor(dir.path(), *session, anchor));
        QVERIFY(writeFile(formalFile(dir.path()), "external edit"));
        QVERIFY(!ReviewStore::isCurrentAnchor(dir.path(), *session, anchor));
    }

    void submitFreezesCommentsAndRetries()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          QStringLiteral("draft"), QStringLiteral("comment_1"), &error),
                 qPrintable(error));
        const auto draftRevision = session->revision;
        QVERIFY2(ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          QStringLiteral("updated draft"), QStringLiteral("comment_1"), &error),
                 qPrintable(error));
        QCOMPARE(session->comments.size(), 1);
        QCOMPARE(session->comments.first().id, QStringLiteral("comment_1"));
        QCOMPARE(session->comments.first().text, QStringLiteral("updated draft"));
        QCOMPARE(session->revision, draftRevision + 1);
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        QVERIFY(session->versions.last().submissionId.startsWith(QStringLiteral("submission_")));
        QVERIFY(!ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          QStringLiteral("after"), QStringLiteral("comment_2"), &error));
        QVERIFY(!ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          QStringLiteral("after"), QStringLiteral("comment_1"), &error));
        QVERIFY(!ReviewStore::deleteComment(dir.path(), *session, QStringLiteral("comment_1"), &error));
        // A committed submission can be retried after a provider failure.
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        QVERIFY2(ReviewStore::verifySubmission(dir.path(), *session, &error), qPrintable(error));
    }

    void verifySubmissionRejectsTamperedSnapshot()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          QStringLiteral("body"), QStringLiteral("comment_1"), &error),
                 qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        ReviewSession tampered = *session;
        tampered.versions.last().summary = QStringLiteral("forged summary");
        QVERIFY(!ReviewStore::verifySubmission(dir.path(), tampered, &error));
        QVERIFY(!error.isEmpty());
    }

    void deleteCommentRules()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          QStringLiteral("one"), QStringLiteral("comment_1"), &error),
                 qPrintable(error));
        QVERIFY(!ReviewStore::deleteComment(dir.path(), *session, QStringLiteral("missing"), &error));
        QVERIFY2(ReviewStore::deleteComment(dir.path(), *session, QStringLiteral("comment_1"), &error),
                 qPrintable(error));
        QVERIFY2(ReviewStore::saveComment(dir.path(), *session, anchorFor(*session),
                                          QStringLiteral("two"), QStringLiteral("comment_2"), &error),
                 qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        QVERIFY(!ReviewStore::deleteComment(dir.path(), *session, QStringLiteral("comment_2"), &error));
    }

    void readCandidateHistoricalAfterAcceptAndReject()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const QString helperPath = QStringLiteral("src/modules/logic/implementation/helper.cpp");
        const GenerationResult value{nodeId, QStringLiteral("Generated module"),
                                     {{candidatePath, {}, QStringLiteral("// one\n")},
                                      {helperPath, {}, QStringLiteral("// two\n")}}};
        QVERIFY(persist(dir.path(), "generation_1", value));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", value,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        auto preview = GenerationService::previewCandidate(dir.path(), "generation_1", nodeId,
                                                           candidatePath, &error);
        QVERIFY2(preview.has_value(), qPrintable(error));
        QVERIFY2(GenerationService::acceptCandidate(dir.path(), *preview, true, std::nullopt, &error),
                 qPrintable(error));
        QVERIFY2(GenerationService::rejectCandidate(dir.path(), "generation_1", nodeId, helperPath, &error),
                 qPrintable(error));

        const auto first = ReviewStore::readCandidate(dir.path(), nodeId, "generation_1",
                                                      findFile(*session, candidatePath), &error);
        QVERIFY2(first.has_value(), qPrintable(error));
        QCOMPARE(*first, QByteArray("// one\n"));
        const auto second = ReviewStore::readCandidate(dir.path(), nodeId, "generation_1",
                                                       findFile(*session, helperPath), &error);
        QVERIFY2(second.has_value(), qPrintable(error));
        QCOMPARE(*second, QByteArray("// two\n"));
        // Tampering the historical candidate bytes must fail the digest check.
        QVERIFY(writeFile(QDir(dir.path()).filePath("candidates/generation_1/" + nodeId + '/' + helperPath),
                          "tampered"));
        QVERIFY(!ReviewStore::readCandidate(dir.path(), nodeId, "generation_1",
                                            findFile(*session, helperPath), &error).has_value());
    }

    void canApplyCompatibilityAndSupersession()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        // No review state: legacy behavior is preserved.
        QVERIFY(ReviewStore::canApply(dir.path(), nodeId, "generation_1", &error));
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY(ReviewStore::canApply(dir.path(), nodeId, "generation_1", &error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        const GenerationResult second = result(QStringLiteral("// regenerated\n"));
        QVERIFY(persist(dir.path(), "generation_2", second));
        QVERIFY2(ReviewStore::appendVersion(dir.path(), *session, "generation_2", second, &error),
                 qPrintable(error));
        QVERIFY(!ReviewStore::canApply(dir.path(), nodeId, "generation_1", &error));
        QVERIFY(ReviewStore::canApply(dir.path(), nodeId, "generation_2", &error));
    }

    void corruptMetadataFailsClosed()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult value = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", value));
        QVERIFY(ReviewStore::openInitial(dir.path(), "generation_1", value,
                                         QStringLiteral("identity"), nullptr).has_value());
        QVERIFY(writeFile(metadataPath(dir.path()), "{ definitely not json"));
        QString error;
        QVERIFY(!ReviewStore::loadLatest(dir.path(), nodeId, &error).has_value());
        QVERIFY(!error.isEmpty());
        QCOMPARE(ReviewStore::initialStatus(dir.path(), nodeId, &error), ReviewStore::InitialStatus::Invalid);
        QVERIFY(!error.isEmpty());
        QVERIFY(!ReviewStore::canApply(dir.path(), nodeId, "generation_1", &error));
        QVERIFY(!error.isEmpty());
    }

    void emptyBaselineRoundTripsAndRejectsMalformedSnapshot()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        QVERIFY(writeFile(formalFile(dir.path()), {}));
        const auto first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first, "identity", &error);
        QVERIFY2(session, qPrintable(error));
        auto loaded = ReviewStore::loadLatest(dir.path(), nodeId, &error);
        QVERIFY2(loaded, qPrintable(error));
        const auto file = findFile(*loaded, candidatePath);
        QCOMPARE(file.baselineSha256, WorkspaceIo::sha256({}));
        QVERIFY(file.baselineContent && file.baselineContent->isEmpty());
        QVERIFY2(ReviewStore::submit(dir.path(), *loaded, &error), qPrintable(error));
        auto bytes = QJsonDocument::fromJson(readFile(metadataPath(dir.path()))).toJson(QJsonDocument::Compact);
        const QByteArray marker = "\"baselineContent\":\"\"";
        QVERIFY(bytes.contains(marker));
        bytes.replace(marker, "\"baselineContent\":\"!!!\"");
        QVERIFY(writeFile(metadataPath(dir.path()), bytes));
        QVERIFY(!ReviewStore::loadLatest(dir.path(), nodeId, &error));
        QVERIFY(!error.isEmpty());
    }

    void editAndAcceptStartsFreshReviewWithEditedBaseline()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const auto first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first, "identity", &error);
        QVERIFY2(session, qPrintable(error));
        auto preview = GenerationService::previewCandidate(dir.path(), "generation_1", nodeId, candidatePath, &error);
        QVERIFY2(preview, qPrintable(error));
        const QByteArray edited = "// reviewer edit\n";
        QVERIFY2(GenerationService::acceptCandidate(dir.path(), *preview, true, edited, &error), qPrintable(error));
        const auto next = result("// next candidate\n");
        QVERIFY(persist(dir.path(), "generation_2", next));
        auto fresh = ReviewStore::openInitial(dir.path(), "generation_2", next, "identity", &error);
        QVERIFY2(fresh, qPrintable(error));
        QVERIFY(fresh->id != session->id);
        QCOMPARE(fresh->versions.size(), 1);
        const auto file = findFile(*fresh, candidatePath);
        QCOMPARE(file.baselineSha256, WorkspaceIo::sha256(edited));
        QVERIFY(file.baselineContent && *file.baselineContent == edited);
        QVERIFY2(ReviewStore::submit(dir.path(), *fresh, &error), qPrintable(error));
        QCOMPARE(readFile(formalFile(dir.path())), edited);
    }

    void regenerationCannotAdoptPredecessorBytesAsBaseline()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const auto first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first, "identity", &error);
        QVERIFY2(session, qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        QVERIFY(writeFile(formalFile(dir.path()), originalContent));
        const auto next = result("// next candidate\n");
        QVERIFY(persist(dir.path(), "generation_2", next));
        QVERIFY(!ReviewStore::appendVersion(dir.path(), *session, "generation_2", next, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY2(ReviewStore::verifySubmission(dir.path(), *session, &error), qPrintable(error));
    }

    void staleDecisionsLeaveEmptyWorkspaceUntouched()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(!GenerationService::rejectCandidate(dir.path(), "missing", nodeId, candidatePath));
        QVERIFY(!GenerationService::cancelCandidate(dir.path(), "missing", nodeId));
        QVERIFY(QDir(dir.path()).isEmpty());
    }

    void decisionsRespectFirstReviewLockBeforeMetadataExists()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const auto first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto preview = GenerationService::previewCandidate(dir.path(), "generation_1", nodeId, candidatePath, &error);
        QVERIFY2(preview, qPrintable(error));
        QVERIFY(QDir(dir.path()).mkpath("reviews"));
        QLockFile lock(dir.filePath("reviews/" + nodeId + ".lock"));
        QVERIFY(lock.tryLock());
        QVERIFY(!QFile::exists(metadataPath(dir.path())));
        const auto manifest = dir.filePath("generation-manifest.json");
        const auto before = readFile(manifest);
        QVERIFY(!GenerationService::acceptCandidate(dir.path(), *preview, true, std::nullopt, &error));
        QVERIFY(error.contains("busy"));
        QVERIFY(!GenerationService::rejectCandidate(dir.path(), "generation_1", nodeId, candidatePath, &error));
        QVERIFY(error.contains("busy"));
        QVERIFY(!GenerationService::cancelCandidate(dir.path(), "generation_1", nodeId, &error));
        QVERIFY(error.contains("busy"));
        QCOMPARE(readFile(manifest), before);
        QVERIFY(!QFile::exists(formalFile(dir.path())));
        lock.unlock();
        QVERIFY2(ReviewStore::openInitial(dir.path(), "generation_1", first, "identity", &error), qPrintable(error));
        QVERIFY2(GenerationService::acceptCandidate(dir.path(), *preview, true, std::nullopt, &error), qPrintable(error));
    }

    void submittedReviewBlocksPreviouslyOpenedPreview()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const auto first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        auto preview = GenerationService::previewCandidate(dir.path(), "generation_1", nodeId,
                                                           candidatePath, &error);
        QVERIFY2(preview.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        QVERIFY(!GenerationService::acceptCandidate(dir.path(), *preview, true, std::nullopt, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFile::exists(QDir(dir.path()).filePath("generated-project/" + candidatePath)));
        QVERIFY2(ReviewStore::verifySubmission(dir.path(), *session, &error), qPrintable(error));
    }

    void acceptCandidateRejectsSupersededEvenWithOverwrite()
    {
        QTemporaryDir dir;
        QVERIFY(scaffold(dir.path()));
        const GenerationResult first = result(QString::fromUtf8(originalContent));
        QVERIFY(persist(dir.path(), "generation_1", first));
        QString error;
        auto session = ReviewStore::openInitial(dir.path(), "generation_1", first,
                                                QStringLiteral("identity"), &error);
        QVERIFY2(session.has_value(), qPrintable(error));
        QVERIFY2(ReviewStore::submit(dir.path(), *session, &error), qPrintable(error));
        const GenerationResult second = result(QStringLiteral("// regenerated\n"));
        QVERIFY(persist(dir.path(), "generation_2", second));
        QVERIFY2(ReviewStore::appendVersion(dir.path(), *session, "generation_2", second, &error),
                 qPrintable(error));

        auto superseded = GenerationService::previewCandidate(dir.path(), "generation_1", nodeId,
                                                              candidatePath, &error);
        QVERIFY2(superseded.has_value(), qPrintable(error));
        QVERIFY(!GenerationService::acceptCandidate(dir.path(), *superseded, true, std::nullopt, &error));
        QVERIFY(!error.isEmpty());

        auto current = GenerationService::previewCandidate(dir.path(), "generation_2", nodeId,
                                                           candidatePath, &error);
        QVERIFY2(current.has_value(), qPrintable(error));
        QVERIFY2(GenerationService::acceptCandidate(dir.path(), *current, true, std::nullopt, &error),
                 qPrintable(error));
    }
};

QTEST_GUILESS_MAIN(ReviewStoreTest)

#include "tst_review_store.moc"
