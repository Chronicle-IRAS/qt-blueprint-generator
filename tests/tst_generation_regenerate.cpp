#include "app/generation_controller.h"
#include "ai/fake_ai_client.h"
#include "generation/project_scaffolder.h"
#include "generation/review_feedback_formatter.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QTemporaryDir>
#include <QtTest>

namespace {

BlueprintDocument document()
{
    BlueprintDocument d;
    d.projectId = "project"; d.projectName = "Demo";
    d.target = "qt6-widgets-cpp17-cmake";
    for (auto p : {qMakePair("start", NodeType::Start), qMakePair("logic", NodeType::LogicModule), qMakePair("end", NodeType::End)}) {
        BlueprintNode n; n.id = p.first; n.type = p.second; n.name = p.first;
        n.description = "Complete contract"; d.nodes.append(n);
    }
    d.edges = {{"a", "start", "logic", {}}, {"b", "logic", "end", {}}};
    return d;
}
QByteArray response()
{
    return R"({"nodeId":"logic","summary":"done","files":[{"path":"src/modules/logic/implementation/worker.cpp","content":"// candidate"}]})";
}
QString workerPath() { return QStringLiteral("src/modules/logic/implementation/worker.cpp"); }
QByteArray readFile(const QString &path) { QFile f(path); if (!f.open(QIODevice::ReadOnly)) return {}; return f.readAll(); }
QMap<QString, QByteArray> fileHashes(const QString &root)
{
    QMap<QString, QByteArray> hashes;
    QDirIterator files(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        hashes.insert(QDir(root).relativeFilePath(path), QCryptographicHash::hash(readFile(path), QCryptographicHash::Sha256));
    }
    return hashes;
}
QStringList regenerationLocks(const QTemporaryDir &dir)
{
    return QDir(dir.filePath("reviews")).entryList({"regenerate.*.lock"}, QDir::Files | QDir::Hidden);
}
class ManualClient : public IAiClient {
public:
    using IAiClient::IAiClient;
    AiRequest last;
    bool synchronous = false;
    void generate(const AiRequest &request) override { last = request; if (synchronous) reply(); }
    void reply() { emit responseReady(last.requestId, response()); }
};

ReviewAnchor currentAnchor(const ReviewSession &session)
{
    const ReviewVersion &version = session.versions.last();
    const ReviewFile &file = version.files.first();
    return ReviewAnchor{version.generationId, file.relativePath, file.candidateSha256, 1, 1};
}

// Scaffold, persist an initial candidate, open a review session, comment on the worker
// file, submit, and return the frozen submitted session (node id "logic").
std::optional<ReviewSession> submitSession(const QString &workspace, QString *error)
{
    if (error) error->clear();
    if (!ProjectScaffolder::create(document(), workspace, error)) return std::nullopt;
    GenerationResult initial;
    initial.nodeId = QStringLiteral("logic");
    initial.summary = QStringLiteral("initial");
    initial.files.append(GeneratedFile{workerPath(), QString(), QStringLiteral("// candidate")});
    if (!GenerationService::persistCandidate(workspace, QStringLiteral("initial_gen"), initial,
                                             QStringLiteral("test-model"), QStringLiteral("initial prompt"), error))
        return std::nullopt;
    auto session = ReviewStore::openInitial(workspace, QStringLiteral("initial_gen"), initial,
                                            QStringLiteral("reviewer@example.com"), error);
    if (!session) return std::nullopt;
    if (!ReviewStore::saveComment(workspace, *session, currentAnchor(*session), QStringLiteral("please fix this"),
                                  QString(), error))
        return std::nullopt;
    if (!ReviewStore::submit(workspace, *session, error)) return std::nullopt;
    return ReviewStore::loadLatest(workspace, QStringLiteral("logic"), error);
}

std::optional<ReviewSession> openCompetingReview(const QString &workspace, QString *error)
{
    const QString generationId = QStringLiteral("competing_gen");
    GenerationResult result;
    result.nodeId = QStringLiteral("logic");
    result.summary = QStringLiteral("competing candidate");
    result.files.append(GeneratedFile{workerPath(), QString(), QStringLiteral("// competing candidate")});
    if (!GenerationService::persistCandidate(workspace, generationId, result,
                                             QStringLiteral("test-model"), QStringLiteral("competing prompt"), error))
        return std::nullopt;
    return ReviewStore::openInitial(workspace, generationId, result, QStringLiteral("reviewer@example.com"), error);
}

std::optional<QJsonObject> feedbackJsonFromPrompt(const QString &prompt)
{
    const int marker = prompt.indexOf(QStringLiteral("Regeneration feedback"));
    if (marker < 0) return std::nullopt;
    const int open = prompt.indexOf('{', marker);
    if (open < 0) return std::nullopt;
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(prompt.mid(open).trimmed().toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) return std::nullopt;
    return doc.object();
}

} // namespace

class GenerationRegenerateTest : public QObject {
    Q_OBJECT
private slots:
    void iterativeSyntheticReplies()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));
        const QString firstGenerationId = submitted->versions.last().generationId;

        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        int regenerated = 0;
        int ready = 0;
        connect(&controller, &GenerationController::candidateRegenerated, [&] { ++regenerated; });
        connect(&controller, &GenerationController::candidateReady, [&] { ++ready; });
        const auto generatedBefore = fileHashes(dir.path() + "/generated-project");

        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        QCOMPARE(controller.state(), GenerationController::State::Generating);
        client->reply();
        QTRY_COMPARE(controller.state(), GenerationController::State::Success);
        QCOMPARE(regenerated, 1);
        QCOMPARE(ready, 0);
        QVERIFY(controller.candidateBatch().has_value());
        QCOMPARE(fileHashes(dir.path() + "/generated-project"), generatedBefore);

        QJsonObject manifest;
        QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
        QCOMPARE(manifest.value("batches").toObject().value(controller.candidateBatch()->generationId)
                     .toObject().value("state").toString(), QString("active"));

        auto second = ReviewStore::loadLatest(dir.path(), "logic", &error);
        QVERIFY2(second.has_value(), qPrintable(error));
        QVERIFY(second->versions.size() == 2);
        QCOMPARE(second->versions.last().parentGenerationId, firstGenerationId);

        QVERIFY(ReviewStore::saveComment(dir.path(), *second, currentAnchor(*second), QStringLiteral("again"), QString(), &error));
        QVERIFY(ReviewStore::submit(dir.path(), *second, &error));

        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *second));
        QCOMPARE(controller.state(), GenerationController::State::Generating);
        client->reply();
        QTRY_COMPARE(controller.state(), GenerationController::State::Success);
        QCOMPARE(regenerated, 2);
        QCOMPARE(ready, 0);

        auto third = ReviewStore::loadLatest(dir.path(), "logic", &error);
        QVERIFY2(third.has_value(), qPrintable(error));
        QVERIFY(third->versions.size() == 3);
        QCOMPARE(third->versions.last().parentGenerationId, second->versions.last().generationId);
        QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
        QVERIFY(manifest.value("batches").toObject().size() == 3);
        QCOMPARE(fileHashes(dir.path() + "/generated-project"), generatedBefore);
    }

    void deterministicFeedback()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));

        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        QCOMPARE(controller.state(), GenerationController::State::Generating);
        const QString prompt = client->last.prompt;

        QVERIFY(prompt.contains("Regeneration feedback"));
        const auto promptJson = feedbackJsonFromPrompt(prompt);
        QVERIFY2(promptJson.has_value(), qPrintable(prompt));
        QVERIFY(promptJson->value("reviewedVersion").isObject());
        QVERIFY(promptJson->value("comments").isArray());
        QVERIFY(promptJson->value("files").isArray());
        QVERIFY(promptJson->value("files").toArray().size() == 1);
        QCOMPARE(promptJson->value("files").toArray().first().toObject().value("path").toString(), workerPath());

        client->reply();
        QTRY_COMPARE(controller.state(), GenerationController::State::Success);

        // Direct formatter assertions: strict JSON, determinism, nullopt cases.
        QString composeError;
        const auto composed = ReviewFeedbackFormatter::compose(dir.path(), *submitted, &composeError);
        QVERIFY2(composed.has_value(), qPrintable(composeError));
        QJsonParseError parse;
        const QJsonDocument doc = QJsonDocument::fromJson(composed->toUtf8(), &parse);
        QCOMPARE(parse.error, QJsonParseError::NoError);
        QVERIFY(doc.isObject());
        const QJsonObject root = doc.object();
        QVERIFY(root.value("reviewedVersion").isObject());
        QVERIFY(root.value("comments").isArray());
        QVERIFY(root.value("files").isArray());

        const QJsonObject reviewed = root.value("reviewedVersion").toObject();
        QCOMPARE(reviewed.value("generationId").toString(), submitted->versions.last().generationId);
        QVERIFY(reviewed.value("parentGenerationId").toString().isEmpty());
        QVERIFY(!reviewed.value("submissionId").toString().isEmpty());
        QCOMPARE(reviewed.value("blueprintSha256").toString(), submitted->blueprintSha256);
        QVERIFY(!reviewed.value("sourceIdentitySha256").toString().isEmpty());
        QCOMPARE(reviewed.value("sessionId").toString(), submitted->id);
        QCOMPARE(reviewed.value("revision").toInteger(), submitted->revision);
        QCOMPARE(reviewed.value("summary").toString(), submitted->versions.last().summary);

        const QJsonArray comments = root.value("comments").toArray();
        QVERIFY(comments.size() == 1);
        const QJsonObject comment = comments.first().toObject();
        QCOMPARE(comment.value("id").toString(), submitted->comments.first().id);
        QCOMPARE(comment.value("path").toString(), workerPath());
        QCOMPARE(comment.value("sha256").toString(), submitted->comments.first().anchor.candidateSha256);
        QCOMPARE(comment.value("firstLine").toInt(), 1);
        QCOMPARE(comment.value("lastLine").toInt(), 1);
        QCOMPARE(comment.value("text").toString(), QStringLiteral("please fix this"));
        QCOMPARE(comment.value("excerpt").toString(), QStringLiteral("// candidate"));

        const QJsonArray files = root.value("files").toArray();
        QVERIFY(files.size() == 1);
        const QJsonObject fileEntry = files.first().toObject();
        QCOMPARE(fileEntry.value("path").toString(), workerPath());
        QCOMPARE(fileEntry.value("sha256").toString(), submitted->versions.last().files.first().candidateSha256);
        QCOMPARE(fileEntry.value("content").toString(), QStringLiteral("// candidate"));

        QString composeError2;
        const auto composed2 = ReviewFeedbackFormatter::compose(dir.path(), *submitted, &composeError2);
        QVERIFY2(composed2.has_value(), qPrintable(composeError2));
        QCOMPARE(*composed, *composed2);

        // Never-submitted session -> nullopt with a non-empty error.
        ReviewSession unsubmitted = *submitted;
        unsubmitted.versions.last().submissionId.clear();
        QString unsubmittedError;
        QVERIFY(!ReviewFeedbackFormatter::compose(dir.path(), unsubmitted, &unsubmittedError).has_value());
        QVERIFY(!unsubmittedError.isEmpty());

        // Tampered reviewed candidate -> strict read refuses, no placeholder.
        const QString candidatePath = dir.path() + "/candidates/initial_gen/logic/src/modules/logic/implementation/worker.cpp";
        QFile candidateFile(candidatePath);
        QVERIFY(candidateFile.open(QIODevice::WriteOnly));
        QVERIFY(candidateFile.write("// tampered") > 0);
        candidateFile.close();
        QString staleError;
        QVERIFY(!ReviewFeedbackFormatter::compose(dir.path(), *submitted, &staleError).has_value());
        QVERIFY(!staleError.isEmpty());
    }

    void wrongState()
    {
        // Starting a review for a different candidate supersedes the submitted session.
        {
            QTemporaryDir dir;
            QString error;
            auto submitted = submitSession(dir.path(), &error);
            QVERIFY2(submitted.has_value(), qPrintable(error));
            auto fresh = openCompetingReview(dir.path(), &error);
            QVERIFY2(fresh.has_value(), qPrintable(error));
            int factoryCalls = 0;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                ++factoryCalls; return new ManualClient(parent);
            });
            QVERIFY(!controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
            QCOMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(controller.errorMessage().contains("review session", Qt::CaseInsensitive));
            QCOMPARE(factoryCalls, 0);
        }
        // Absent node: no stored record.
        {
            QTemporaryDir dir;
            ReviewSession fabricated;
            fabricated.id = QStringLiteral("review_absent");
            fabricated.nodeId = QStringLiteral("logic");
            fabricated.revision = 1;
            int factoryCalls = 0;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                ++factoryCalls; return new ManualClient(parent);
            });
            QVERIFY(!controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, fabricated));
            QCOMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(controller.errorMessage().contains("review session", Qt::CaseInsensitive));
            QCOMPARE(factoryCalls, 0);
        }
        // Unsubmitted session: stored latest version has no submissionId.
        {
            QTemporaryDir dir;
            QString error;
            QVERIFY(ProjectScaffolder::create(document(), dir.path(), &error));
            GenerationResult initial;
            initial.nodeId = QStringLiteral("logic");
            initial.summary = QStringLiteral("initial");
            initial.files.append(GeneratedFile{workerPath(), QString(), QStringLiteral("// candidate")});
            QVERIFY(GenerationService::persistCandidate(dir.path(), QStringLiteral("initial_gen"), initial,
                                                        QStringLiteral("test-model"), QStringLiteral("prompt"), &error));
            auto session = ReviewStore::openInitial(dir.path(), QStringLiteral("initial_gen"), initial,
                                                    QStringLiteral("reviewer@example.com"), &error);
            QVERIFY2(session.has_value(), qPrintable(error));
            QVERIFY(ReviewStore::saveComment(dir.path(), *session, currentAnchor(*session), QStringLiteral("note"), QString(), &error));
            auto unsubmitted = ReviewStore::loadLatest(dir.path(), "logic", &error);
            QVERIFY2(unsubmitted.has_value(), qPrintable(error));
            QVERIFY(unsubmitted->versions.last().submissionId.isEmpty());
            int factoryCalls = 0;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                ++factoryCalls; return new ManualClient(parent);
            });
            QVERIFY(!controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *unsubmitted));
            QCOMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(controller.errorMessage().contains("review session", Qt::CaseInsensitive));
            QCOMPARE(factoryCalls, 0);
        }
    }

    void regenerateRechecksBeforeDispatch_data()
    {
        QTest::addColumn<bool>("replaceReview");
        QTest::newRow("context-changed") << false;
        QTest::newRow("review-replaced") << true;
    }

    void regenerateRechecksBeforeDispatch()
    {
        QFETCH(bool, replaceReview);
        QTemporaryDir dir;
        QString error;
        const auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted, qPrintable(error));
        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        bool valid = true;
        connect(&controller, &GenerationController::stateChanged, [&](GenerationController::State state) {
            if (state != GenerationController::State::Generating) return;
            if (replaceReview) {
                QVERIFY2(openCompetingReview(dir.path(), &error), qPrintable(error));
            } else {
                valid = false;
            }
        });
        QVERIFY(!controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly,
                                       *submitted, [&](QString *) { return valid; }));
        QVERIFY(client && client->last.requestId.isNull());
        QCOMPARE(controller.state(), GenerationController::State::Failed);
        QVERIFY(!controller.candidateBatch());
        QVERIFY(regenerationLocks(dir).isEmpty());
    }

    void staleAppendVersionRevert()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));

        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        int regenerated = 0;
        connect(&controller, &GenerationController::candidateRegenerated, [&] { ++regenerated; });
        const auto generatedBefore = fileHashes(dir.path() + "/generated-project");

        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        QCOMPARE(controller.state(), GenerationController::State::Generating);

        // A competing review advances the stored revision while the provider is running.
        auto fresh = openCompetingReview(dir.path(), &error);
        QVERIFY2(fresh.has_value(), qPrintable(error));
        // Only the active request's lock may disappear when its stale reply arrives.
        const auto locks = regenerationLocks(dir);
        QCOMPARE(locks.size(), 1);
        auto snapshot = fileHashes(dir.path());
        QVERIFY(snapshot.remove("reviews/" + locks.first()));

        client->reply();
        QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
        QVERIFY(controller.errorMessage().contains("review session", Qt::CaseInsensitive));
        QCOMPARE(regenerated, 0);
        QVERIFY(!controller.candidateBatch().has_value());
        QCOMPARE(fileHashes(dir.path() + "/generated-project"), generatedBefore);

        QJsonObject manifest;
        QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
        const QJsonObject batches = manifest.value("batches").toObject();
        int active = 0;
        int cancelled = 0;
        for (auto it = batches.begin(); it != batches.end(); ++it) {
            const QString state = it.value().toObject().value("state").toString();
            if (state == "active") ++active;
            else if (state == "cancelled") ++cancelled;
        }
        QCOMPARE(active, 2);
        QCOMPARE(cancelled, 0);
        QCOMPARE(fileHashes(dir.path()), snapshot);
        QCOMPARE(batches.value(QStringLiteral("competing_gen")).toObject().value(QStringLiteral("state")).toString(),
                 QStringLiteral("active"));

        auto after = ReviewStore::loadLatest(dir.path(), "logic", &error);
        QVERIFY2(after.has_value(), qPrintable(error));
        QCOMPARE(after->id, fresh->id);
        QCOMPARE(after->revision, fresh->revision);
    }

    void maliciousOrInvalidOutputs()
    {
        // Invalid JSON from the model: sanitized failure, no new batch.
        {
            QTemporaryDir dir;
            QString error;
            auto submitted = submitSession(dir.path(), &error);
            QVERIFY2(submitted.has_value(), qPrintable(error));
            GenerationController controller([](const AiProviderSettings &, QObject *parent) {
                auto *fake = new FakeAiClient(parent);
                fake->setSuccessfulResponse("secret invalid JSON");
                return fake;
            });
            int regenerated = 0;
            connect(&controller, &GenerationController::candidateRegenerated, [&] { ++regenerated; });
            QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(controller.errorMessage().contains("invalid", Qt::CaseInsensitive));
            QVERIFY(!controller.errorMessage().contains("secret"));
            QCOMPARE(regenerated, 0);
            QJsonObject manifest;
            QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
            QVERIFY(manifest.value("batches").toObject().size() == 1);
        }
        // Response omitting the existing candidate path: failed, no new pending batch.
        {
            QTemporaryDir dir;
            QString error;
            auto submitted = submitSession(dir.path(), &error);
            QVERIFY2(submitted.has_value(), qPrintable(error));
            const QByteArray missing = R"({"nodeId":"logic","summary":"done","files":[{"path":"src/modules/logic/implementation/other.cpp","content":"// other"}]})";
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                auto *fake = new FakeAiClient(parent);
                fake->setSuccessfulResponse(missing);
                return fake;
            });
            int regenerated = 0;
            connect(&controller, &GenerationController::candidateRegenerated, [&] { ++regenerated; });
            QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(controller.errorMessage().contains("omitted", Qt::CaseInsensitive));
            QCOMPARE(regenerated, 0);
            QJsonObject manifest;
            QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
            QVERIFY(manifest.value("batches").toObject().size() == 1);
        }
    }

    void concurrentRegeneration_data()
    {
        QTest::addColumn<QString>("outcome");
        for (const char *outcome : {"cancel", "reset", "failure", "success", "destroy"})
            QTest::newRow(outcome) << QString::fromLatin1(outcome);
    }

    void concurrentRegeneration()
    {
        QFETCH(QString, outcome);
        QTemporaryDir dir;
        QString error;
        const auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));
        const auto before = fileHashes(dir.path());
        const auto start = [&](GenerationController &controller) {
            return controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted);
        };
        ManualClient *firstClient = nullptr, *secondClient = nullptr;
        QObject owner;
        auto *first = new GenerationController([&](const AiProviderSettings &, QObject *parent) {
            return firstClient = new ManualClient(parent);
        }, &owner);
        GenerationController second([&](const AiProviderSettings &, QObject *parent) {
            return secondClient = new ManualClient(parent);
        });
        QVERIFY(start(*first));
        QVERIFY(firstClient && !firstClient->last.requestId.isNull());
        QVERIFY(!start(second));
        QVERIFY(!secondClient || secondClient->last.requestId.isNull());
        QCOMPARE(second.state(), GenerationController::State::Failed);
        QVERIFY(second.errorMessage().contains("in progress"));
        QCOMPARE(first->state(), GenerationController::State::Generating);

        // Retry must not depend on an event loop processing deferred deletes.
        bool releasedOnSignal = false;
        connect(first, &GenerationController::stateChanged, [&] {
            releasedOnSignal = regenerationLocks(dir).isEmpty();
        });
        if (outcome == "cancel") first->cancel();
        else if (outcome == "reset") first->resetContext();
        else if (outcome == "failure") emit firstClient->responseReady(firstClient->last.requestId, "invalid");
        else if (outcome == "success") firstClient->reply();
        else delete first;
        if (outcome != "destroy") QVERIFY(releasedOnSignal);
        if (outcome == "success") {
            QCOMPARE(first->state(), GenerationController::State::Success);
            QVERIFY(!start(second));
            QVERIFY(!secondClient || secondClient->last.requestId.isNull());
            return;
        }
        QCOMPARE(fileHashes(dir.path()), before);
        QVERIFY(start(second));
        QVERIFY(secondClient && !secondClient->last.requestId.isNull());
        second.cancel();
        QCOMPARE(fileHashes(dir.path()), before);
    }

    void regenerationLockCaseAlias()
    {
        QTemporaryDir dir;
        QString error;
        const auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted, qPrintable(error));
        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        const auto start = [&] {
            return controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted);
        };
        QVERIFY(start());
        const auto locks = regenerationLocks(dir);
        QCOMPARE(locks.size(), 1);
        controller.cancel();
        QFile alias(dir.filePath("reviews/" + locks.first().toUpper()));
        QVERIFY(alias.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        alias.close();
        client = nullptr;
        const auto before = fileHashes(dir.path());
        QVERIFY(!start());
        QVERIFY(!client || client->last.requestId.isNull());
        QVERIFY(controller.errorMessage().contains("Cannot lock"));
        QCOMPARE(fileHashes(dir.path()), before);
    }

    void distinctSubmissionsCanRegenerate()
    {
        QTemporaryDir dir;
        QString error;
        const auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted, qPrintable(error));
        ManualClient *firstClient = nullptr, *secondClient = nullptr;
        GenerationController first([&](const AiProviderSettings &, QObject *parent) {
            return firstClient = new ManualClient(parent);
        });
        GenerationController second([&](const AiProviderSettings &, QObject *parent) {
            return secondClient = new ManualClient(parent);
        });
        constexpr auto mode = ProjectScaffolder::Mode::ModulesOnly;
        QVERIFY(first.regenerate(document(), dir.path(), {}, mode, *submitted));
        auto other = openCompetingReview(dir.path(), &error);
        QVERIFY2(other, qPrintable(error));
        QVERIFY(ReviewStore::saveComment(dir.path(), *other, currentAnchor(*other), "other feedback", {}, &error));
        QVERIFY(ReviewStore::submit(dir.path(), *other, &error));
        QVERIFY(second.regenerate(document(), dir.path(), {}, mode, *other));
        QVERIFY(secondClient && !secondClient->last.requestId.isNull());
        QCOMPARE(regenerationLocks(dir).size(), 2);
        firstClient->reply();
        QCOMPARE(first.state(), GenerationController::State::Failed);
        QCOMPARE(regenerationLocks(dir).size(), 1);
        secondClient->reply();
        QCOMPARE(second.state(), GenerationController::State::Success);
        QVERIFY(regenerationLocks(dir).isEmpty());
    }

    void cancellation()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));
        const QByteArray manifestBefore = readFile(dir.path() + "/generation-manifest.json");

        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        int regenerated = 0;
        connect(&controller, &GenerationController::candidateRegenerated, [&] { ++regenerated; });

        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        QCOMPARE(controller.state(), GenerationController::State::Generating);
        controller.cancel();
        QCOMPARE(controller.state(), GenerationController::State::Cancelled);
        client->reply();
        QCOMPARE(controller.state(), GenerationController::State::Cancelled);
        QCOMPARE(regenerated, 0);
        QVERIFY(!controller.candidateBatch().has_value());
        QCOMPARE(readFile(dir.path() + "/generation-manifest.json"), manifestBefore);

        auto after = ReviewStore::loadLatest(dir.path(), "logic", &error);
        QVERIFY2(after.has_value(), qPrintable(error));
        QCOMPARE(after->revision, submitted->revision);
    }

    void finalFormalFileUnchanged()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));
        const auto before = fileHashes(dir.path() + "/generated-project");

        // Cancellation.
        {
            ManualClient *client = nullptr;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                return client = new ManualClient(parent);
            });
            QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
            controller.cancel();
            client->reply();
            QCOMPARE(controller.state(), GenerationController::State::Cancelled);
            QCOMPARE(fileHashes(dir.path() + "/generated-project"), before);
        }
        // Invalid output.
        {
            auto current = ReviewStore::loadLatest(dir.path(), "logic", &error);
            QVERIFY2(current.has_value(), qPrintable(error));
            GenerationController controller([](const AiProviderSettings &, QObject *parent) {
                auto *fake = new FakeAiClient(parent);
                fake->setSuccessfulResponse("secret invalid JSON");
                return fake;
            });
            QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *current));
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
            QCOMPARE(fileHashes(dir.path() + "/generated-project"), before);
        }
        // Stale appendVersion.
        {
            ManualClient *client = nullptr;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                return client = new ManualClient(parent);
            });
            QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
            const auto fresh = openCompetingReview(dir.path(), &error);
            QVERIFY2(fresh.has_value(), qPrintable(error));
            client->reply();
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
            QCOMPARE(fileHashes(dir.path() + "/generated-project"), before);
        }
    }

    void synchronousClient()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));
        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            auto *manual = new ManualClient(parent);
            manual->synchronous = true;
            client = manual;
            return manual;
        });
        int regenerated = 0;
        connect(&controller, &GenerationController::candidateRegenerated, [&] { ++regenerated; });
        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        QCOMPARE(controller.state(), GenerationController::State::Success);
        QCOMPARE(regenerated, 1);
        QVERIFY(controller.candidateBatch().has_value());
    }

    void contextGuard()
    {
        // First-call guard failure: rejected before a client is created.
        {
            QTemporaryDir dir;
            QString error;
            auto submitted = submitSession(dir.path(), &error);
            QVERIFY2(submitted.has_value(), qPrintable(error));
            int factoryCalls = 0;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                ++factoryCalls; return new ManualClient(parent);
            });
            QVERIFY(!controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted,
                [](QString *guardError) {
                    if (guardError) *guardError = QStringLiteral("selection moved");
                    return false;
                }));
            QCOMPARE(controller.state(), GenerationController::State::Failed);
            QCOMPARE(factoryCalls, 0);
            QVERIFY(controller.errorMessage().contains("context changed", Qt::CaseInsensitive));
        }
        // Invalidate the context after dispatch. A pending reply must not be saved.
        {
            QTemporaryDir dir;
            QString error;
            auto submitted = submitSession(dir.path(), &error);
            QVERIFY2(submitted.has_value(), qPrintable(error));
            ManualClient *client = nullptr;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                return client = new ManualClient(parent);
            });
            int regenerated = 0;
            connect(&controller, &GenerationController::candidateRegenerated, [&] { ++regenerated; });
            bool valid = true;
            const auto before = fileHashes(dir.path() + "/generated-project");
            QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted,
                [&](QString *guardError) {
                    if (!valid) {
                        if (guardError) *guardError = QStringLiteral("selection moved");
                        return false;
                    }
                    return true;
                }));
            QCOMPARE(controller.state(), GenerationController::State::Generating);
            valid = false;
            client->reply();
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
            QCOMPARE(regenerated, 0);
            QVERIFY(!controller.candidateBatch().has_value());
            QCOMPARE(fileHashes(dir.path() + "/generated-project"), before);
            QJsonObject manifest;
            QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
            QVERIFY(manifest.value("batches").toObject().size() == 1);
        }
    }

    void busy()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));
        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        QCOMPARE(controller.state(), GenerationController::State::Generating);
        QVERIFY(!controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        QCOMPARE(controller.state(), GenerationController::State::Generating);
        client->reply();
        QTRY_COMPARE(controller.state(), GenerationController::State::Success);
    }

    void supersedeParentBatch()
    {
        QTemporaryDir dir;
        QString error;
        auto submitted = submitSession(dir.path(), &error);
        QVERIFY2(submitted.has_value(), qPrintable(error));
        const QString parentGenerationId = submitted->versions.last().generationId;

        ManualClient *client = nullptr;
        GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
            return client = new ManualClient(parent);
        });
        QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
        client->reply();
        QTRY_COMPARE(controller.state(), GenerationController::State::Success);
        QVERIFY(controller.candidateBatch().has_value());

        QJsonObject manifest;
        QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
        const QJsonObject batches = manifest.value("batches").toObject();
        const QJsonObject parentBatch = batches.value(parentGenerationId).toObject();
        QCOMPARE(parentBatch.value("state").toString(), QString("cancelled"));
        const QJsonObject parentFiles = parentBatch.value("files").toObject();
        QVERIFY(!parentFiles.isEmpty());
        for (auto it = parentFiles.begin(); it != parentFiles.end(); ++it)
            QCOMPARE(it.value().toObject().value("state").toString(), QString("rejected"));

        QVERIFY(QFileInfo::exists(dir.path() + "/candidates/" + parentGenerationId + "/logic/" + workerPath()));

        const QString newGenerationId = controller.candidateBatch()->generationId;
        QCOMPARE(batches.value(newGenerationId).toObject().value("state").toString(), QString("active"));
    }

    void baselinePreflight()
    {
        // Before dispatch: a formal file appearing fails synchronously, no client created.
        {
            QTemporaryDir dir;
            QString error;
            auto submitted = submitSession(dir.path(), &error);
            QVERIFY2(submitted.has_value(), qPrintable(error));
            const QString formalPath = dir.path() + "/generated-project/" + workerPath();
            QVERIFY(QDir().mkpath(QFileInfo(formalPath).absolutePath()));
            QFile file(formalPath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write("// manual") > 0);
            file.close();

            int factoryCalls = 0;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                ++factoryCalls; return new ManualClient(parent);
            });
            QVERIFY(!controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
            QCOMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(controller.errorMessage().contains("changed on disk", Qt::CaseInsensitive));
            QCOMPARE(factoryCalls, 0);
        }
        // After response: a formal file appearing after dispatch aborts before persist.
        {
            QTemporaryDir dir;
            QString error;
            auto submitted = submitSession(dir.path(), &error);
            QVERIFY2(submitted.has_value(), qPrintable(error));
            const qint64 revisionBefore = submitted->revision;

            ManualClient *client = nullptr;
            GenerationController controller([&](const AiProviderSettings &, QObject *parent) {
                return client = new ManualClient(parent);
            });
            QVERIFY(controller.regenerate(document(), dir.path(), {}, ProjectScaffolder::Mode::ModulesOnly, *submitted));
            QCOMPARE(controller.state(), GenerationController::State::Generating);

            const QString formalPath = dir.path() + "/generated-project/" + workerPath();
            QVERIFY(QDir().mkpath(QFileInfo(formalPath).absolutePath()));
            QFile file(formalPath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write("// manual") > 0);
            file.close();
            const auto afterCreate = fileHashes(dir.path() + "/generated-project");

            client->reply();
            QTRY_COMPARE(controller.state(), GenerationController::State::Failed);
            QVERIFY(controller.errorMessage().contains("changed on disk", Qt::CaseInsensitive));

            QJsonObject manifest;
            QVERIFY(WorkspaceIo::loadManifest(dir.path(), manifest, &error));
            QVERIFY(manifest.value("batches").toObject().size() == 1);

            auto after = ReviewStore::loadLatest(dir.path(), "logic", &error);
            QVERIFY2(after.has_value(), qPrintable(error));
            QCOMPARE(after->revision, revisionBefore);
            QCOMPARE(fileHashes(dir.path() + "/generated-project"), afterCreate);
        }
    }
};

QTEST_GUILESS_MAIN(GenerationRegenerateTest)
#include "tst_generation_regenerate.moc"
