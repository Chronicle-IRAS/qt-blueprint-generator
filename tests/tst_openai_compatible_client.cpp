#include "ai/openai_compatible_client.h"
#include "ai_credential_test_store.h"
#include "ai_network_stub.h"

#include <QSettings>
#include <QTemporaryDir>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSignalSpy>
#include <QTimer>
#include <QVector>
#include <QtTest>

#include <chrono>
#include <cstring>
#include <functional>

namespace {

class EnvironmentVariableGuard final
{
public:
    EnvironmentVariableGuard(const QByteArray &name, const QByteArray &value)
        : m_name(name)
        , m_wasSet(qEnvironmentVariableIsSet(name.constData()))
        , m_previousValue(qgetenv(name.constData()))
    {
        qputenv(m_name.constData(), value);
    }

    ~EnvironmentVariableGuard()
    {
        if (m_wasSet) {
            qputenv(m_name.constData(), m_previousValue);
        } else {
            qunsetenv(m_name.constData());
        }
    }

private:
    QByteArray m_name;
    bool m_wasSet = false;
    QByteArray m_previousValue;
};

AiClientError errorAt(const QSignalSpy &spy, int index = 0)
{
    return qvariant_cast<AiClientError>(spy.at(index).at(1));
}

void verifySanitized(const AiClientError &error)
{
    QVERIFY(!error.safeMessage.isEmpty());
    QVERIFY(!error.safeMessage.contains(QStringLiteral("request-prompt-secret")));
    QVERIFY(!error.safeMessage.contains(QStringLiteral("api-key-secret")));
    QVERIFY(!error.safeMessage.contains(QStringLiteral("provider-body-secret")));
    QVERIFY(!error.safeMessage.contains(QStringLiteral("network secret")));
}

} // namespace

class OpenAiCompatibleClientTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void rejectsInvalidConfigurationWithoutNetwork_data();
    void rejectsInvalidConfigurationWithoutNetwork();
    void rejectsInvalidProbeTokenLimitWithoutNetwork();
    void reportsUnavailableNetworkManagerWithoutStartingRequest();
    void reportsMissingCredentialWithoutNetwork();
    void validatesEnvironmentBeforeSending();
    void usesSelectedCredentialPerRequest();
    void rejectsCredentialEcho_data();
    void rejectsCredentialEcho();
    void classifiesNetworkAndTimeoutFailures_data();
    void classifiesNetworkAndTimeoutFailures();
    void classifiesHttpFailures_data();
    void classifiesHttpFailures();
    void recognizesTrustedModelNotFoundCode_data();
    void recognizesTrustedModelNotFoundCode();
    void authenticationStatusCannotBeOverriddenByProviderCode();
    void rejectsInvalidSuccessfulResponses_data();
    void rejectsInvalidSuccessfulResponses();
    void sendsOptionalProbeFieldsOnlyWhenRequested();
    void reportsMissingHttpStatusAsInvalidResponse();
    void enforcesWireLimitWithSanitizedFailure();
    void handlesChunkedBoundaryAndCumulativeOverflowOnce();
    void failsOnceWhenInjectedManagerIsDestroyed();
};

void OpenAiCompatibleClientTest::initTestCase()
{
    qRegisterMetaType<AiClientError>();
}

void OpenAiCompatibleClientTest::rejectsInvalidConfigurationWithoutNetwork_data()
{
    QTest::addColumn<QUrl>("endpoint");
    QTest::addColumn<QString>("model");
    QTest::addColumn<qint64>("wireLimit");
    QTest::addColumn<int>("timeoutMs");
    QTest::addColumn<bool>("nullRequestId");

    QTest::newRow("insecure-endpoint") << QUrl(QStringLiteral("http://example.invalid/chat"))
                                        << QStringLiteral("model") << qint64(1024) << 100 << false;
    QTest::newRow("endpoint-user-info") << QUrl(QStringLiteral("https://user@example.invalid/chat"))
                                        << QStringLiteral("model") << qint64(1024) << 100 << false;
    QTest::newRow("endpoint-query") << QUrl(QStringLiteral("https://example.invalid/chat?secret=1"))
                                    << QStringLiteral("model") << qint64(1024) << 100 << false;
    QTest::newRow("empty-model") << QUrl(QStringLiteral("https://example.invalid/chat"))
                                 << QString() << qint64(1024) << 100 << false;
    QTest::newRow("negative-wire-limit") << QUrl(QStringLiteral("https://example.invalid/chat"))
                                         << QStringLiteral("model") << qint64(-1) << 100 << false;
    QTest::newRow("invalid-timeout") << QUrl(QStringLiteral("https://example.invalid/chat"))
                                     << QStringLiteral("model") << qint64(1024) << 0 << false;
    QTest::newRow("null-request-id") << QUrl(QStringLiteral("https://example.invalid/chat"))
                                     << QStringLiteral("model") << qint64(1024) << 100 << true;
}

void OpenAiCompatibleClientTest::rejectsInvalidConfigurationWithoutNetwork()
{
    QFETCH(QUrl, endpoint);
    QFETCH(QString, model);
    QFETCH(qint64, wireLimit);
    QFETCH(int, timeoutMs);
    QFETCH(bool, nullRequestId);
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    OpenAiCompatibleClient client(endpoint,
                                  model,
                                  &manager,
                                  std::chrono::milliseconds(timeoutMs));
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({nullRequestId ? QUuid{} : QUuid::createUuid(),
                     QStringLiteral("request-prompt-secret"),
                     wireLimit});

    QVERIFY(failureSpy.wait(500));
    QCOMPARE(manager.requests.size(), 0);
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::InvalidConfiguration);
    QCOMPARE(error.httpStatus, 0);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::rejectsInvalidProbeTokenLimitWithoutNetwork()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);
    AiRequest request{QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024};
    request.maxTokens = 0;

    client.generate(request);

    QVERIFY(failureSpy.wait(500));
    QCOMPARE(manager.requests.size(), 0);
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::InvalidConfiguration);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::reportsUnavailableNetworkManagerWithoutStartingRequest()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  static_cast<QNetworkAccessManager *>(nullptr));
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::Network);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::reportsMissingCredentialWithoutNetwork()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", QByteArray{});
    StubNetworkAccessManager manager;
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024});

    QVERIFY(failureSpy.wait(500));
    QCOMPARE(manager.requests.size(), 0);
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::CredentialUnavailable);
    QCOMPARE(error.httpStatus, 0);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::validatesEnvironmentBeforeSending()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "  trimmed-key\r\n");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({providerEnvelope("ok")});
    OpenAiCompatibleClient client(QUrl("https://example.invalid/chat"), "model", &manager);
    QSignalSpy failures(&client, &IAiClient::requestFailed);
    QSignalSpy responses(&client, &IAiClient::responseReady);
    client.generate({QUuid::createUuid(), "probe"});
    QTRY_COMPARE(responses.size(), 1);
    QCOMPARE(manager.requests.front().rawHeader("Authorization"), QByteArray("Bearer trimmed-key"));
    for (const auto &invalid : {QByteArray("bad key"), QByteArray("bad\nkey"),
                                QByteArray("bad\r\nAuthorization: second"),
                                QByteArray("密钥"), QByteArray(2049, 'x')}) {
        QVERIFY(qputenv("BLUEPRINT_AI_API_KEY", invalid));
        client.generate({QUuid::createUuid(), "probe"});
        QTRY_COMPARE(failures.size(), 1);
        QCOMPARE(errorAt(failures).kind, AiErrorKind::CredentialUnavailable);
        QCOMPARE(manager.requests.size(), 1);
        failures.clear();
    }
}

void OpenAiCompatibleClientTest::usesSelectedCredentialPerRequest()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "not-a-fallback");
    QTemporaryDir dir;
    QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
    MemoryCredentialStore store;
    AiProviderSettings provider;
    provider.endpoint = QUrl("https://example.invalid/chat");
    StubNetworkAccessManager manager;
    OpenAiCompatibleClient client(provider.endpoint, provider.model, &manager);
    QSignalSpy failures(&client, &IAiClient::requestFailed);
    QSignalSpy responses(&client, &IAiClient::responseReady);
    for (auto source : {AiCredentialSource::Session, AiCredentialSource::WindowsCredential}) {
        provider.credentialSource = source;
        client.setCredentialSource(source, store);
        for (const auto &key : {QByteArray("first-key"), QByteArray("second-key")}) {
            QCOMPARE(store.save(settings, provider, key).failure, AiCredentialStore::Failure::None);
            manager.enqueueResponse({providerEnvelope("ok")});
            client.generate({QUuid::createUuid(), "probe"});
            QTRY_COMPARE(responses.size(), 1);
            QCOMPARE(manager.requests.last().rawHeader("Authorization"), QByteArray("Bearer ") + key);
            QVERIFY(!manager.requestBodies.last().contains(key));
            responses.clear();
        }
        const auto count = manager.requests.size();
        OpenAiCompatibleClient other(QUrl("https://elsewhere.invalid/chat"), provider.model, &manager);
        other.setCredentialSource(source, store);
        QSignalSpy rejected(&other, &IAiClient::requestFailed);
        other.generate({QUuid::createUuid(), "probe"});
        QTRY_COMPARE(rejected.size(), 1);
        QCOMPARE(errorAt(rejected).kind, AiErrorKind::CredentialUnavailable);
        QCOMPARE(store.save(settings, provider, QByteArray()).failure, AiCredentialStore::Failure::None);
        client.generate({QUuid::createUuid(), "probe"});
        QTRY_COMPARE(failures.size(), 1);
        QCOMPARE(errorAt(failures).kind, AiErrorKind::CredentialUnavailable);
        QCOMPARE(manager.requests.size(), count);
        failures.clear();
    }
}

void OpenAiCompatibleClientTest::rejectsCredentialEcho_data()
{
    QTest::addColumn<QByteArray>("text");
    QTest::newRow("plain") << QByteArray("generated code contains api-key-secret");
    QTest::newRow("inner-content") << QByteArray(R"({"nodeId":"demo","summary":"ok","files":[{"path":"a.cpp","content":"part api\u002dkey-secret"}]})");
    QTest::newRow("escaped-key") << QByteArray(R"({"files":[{"api-k\u0065y-secret":"safe"}]})");
    QTest::newRow("nested-array") << QByteArray(R"([[{"summary":"\u0061pi-key-secret"}]])");
    QTest::newRow("property-literal") << QByteArray(R"({"edits":[{"kind":"node-property","valueLiteral":"\"api\\u002dkey-secret\""}]})");
    QTest::newRow("fenced") << QByteArray("```json\r\n") + R"({"part":"api-key-\u0073ecret"})" + "\r\n```\n";
}

void OpenAiCompatibleClientTest::rejectsCredentialEcho()
{
    QFETCH(QByteArray, text);
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({providerEnvelope(text)});
    OpenAiCompatibleClient client(QUrl("https://example.invalid/chat"), "model", &manager);
    QSignalSpy failures(&client, &IAiClient::requestFailed);
    QSignalSpy responses(&client, &IAiClient::responseReady);
    client.generate({QUuid::createUuid(), "probe"});
    qputenv("BLUEPRINT_AI_API_KEY", "rotated-after-request");
    QTRY_COMPARE(failures.size(), 1);
    QCOMPARE(errorAt(failures).kind, AiErrorKind::InvalidResponse);
    verifySanitized(errorAt(failures));
    QCOMPARE(responses.size(), 0);
}

void OpenAiCompatibleClientTest::classifiesNetworkAndTimeoutFailures_data()
{
    QTest::addColumn<QNetworkReply::NetworkError>("networkError");
    QTest::addColumn<AiErrorKind>("expectedKind");

    QTest::newRow("network") << QNetworkReply::HostNotFoundError << AiErrorKind::Network;
    QTest::newRow("qt-timeout") << QNetworkReply::TimeoutError << AiErrorKind::Timeout;
    QTest::newRow("transfer-timeout-cancel") << QNetworkReply::OperationCanceledError
                                              << AiErrorKind::Timeout;
}

void OpenAiCompatibleClientTest::classifiesNetworkAndTimeoutFailures()
{
    QFETCH(QNetworkReply::NetworkError, networkError);
    QFETCH(AiErrorKind, expectedKind);
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({QByteArray("provider-body-secret"), 0, networkError, true, false});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, expectedKind);
    QCOMPARE(error.httpStatus, 0);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::classifiesHttpFailures_data()
{
    QTest::addColumn<int>("status");
    QTest::addColumn<AiErrorKind>("expectedKind");

    QTest::newRow("unauthorized") << 401 << AiErrorKind::Authentication;
    QTest::newRow("forbidden") << 403 << AiErrorKind::Authentication;
    QTest::newRow("payment") << 402 << AiErrorKind::PaymentRequired;
    QTest::newRow("endpoint") << 404 << AiErrorKind::EndpointNotFound;
    QTest::newRow("rate-limited") << 429 << AiErrorKind::RateLimited;
    QTest::newRow("request-timeout") << 408 << AiErrorKind::Timeout;
    QTest::newRow("server-error") << 500 << AiErrorKind::ProviderUnavailable;
    QTest::newRow("provider-unavailable") << 503 << AiErrorKind::ProviderUnavailable;
    QTest::newRow("other") << 400 << AiErrorKind::Unknown;
}

void OpenAiCompatibleClientTest::classifiesHttpFailures()
{
    QFETCH(int, status);
    QFETCH(AiErrorKind, expectedKind);
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({QByteArray("provider-body-secret"), status});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, expectedKind);
    QCOMPARE(error.httpStatus, status);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::recognizesTrustedModelNotFoundCode_data()
{
    QTest::addColumn<int>("status");

    QTest::newRow("bad-request") << 400;
    QTest::newRow("not-found") << 404;
}

void OpenAiCompatibleClientTest::recognizesTrustedModelNotFoundCode()
{
    QFETCH(int, status);
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({QByteArray(R"({"error":{"code":"model_not_found","message":"provider-body-secret"}})"),
                             status});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::ModelNotFound);
    QCOMPARE(error.httpStatus, status);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::authenticationStatusCannotBeOverriddenByProviderCode()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({QByteArray(R"({"error":{"code":"model_not_found","message":"provider-body-secret"}})"),
                             401});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::Authentication);
    QCOMPARE(error.httpStatus, 401);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::rejectsInvalidSuccessfulResponses_data()
{
    QTest::addColumn<QByteArray>("body");

    QTest::newRow("invalid-json") << QByteArray("provider-body-secret");
    QTest::newRow("missing-choices") << QByteArray(R"({"provider-body-secret":true})");
    QTest::newRow("invalid-content")
        << QByteArray(R"({"choices":[{"message":{"content":{"provider-body-secret":true}}}]})");
}

void OpenAiCompatibleClientTest::rejectsInvalidSuccessfulResponses()
{
    QFETCH(QByteArray, body);
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({body, 200});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 4096});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::InvalidResponse);
    QCOMPARE(error.httpStatus, 200);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::sendsOptionalProbeFieldsOnlyWhenRequested()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({providerEnvelope(QByteArray("normal"))});
    manager.enqueueResponse({providerEnvelope(QByteArray("probe"))});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy successSpy(&client, &IAiClient::responseReady);
    AiRequest normal{QUuid::createUuid(), QStringLiteral("normal prompt"), 4096};
    AiRequest probe{QUuid::createUuid(), QStringLiteral("probe prompt"), 4096};
    probe.maxTokens = 8;
    probe.disableThinking = true;

    client.generate(normal);
    client.generate(probe);

    QTRY_COMPARE_WITH_TIMEOUT(successSpy.count(), 2, 500);
    QCOMPARE(manager.requestBodies.size(), 2);
    const QJsonObject normalBody = QJsonDocument::fromJson(manager.requestBodies.at(0)).object();
    QVERIFY(!normalBody.contains(QStringLiteral("max_tokens")));
    QVERIFY(!normalBody.contains(QStringLiteral("thinking")));
    const QJsonObject probeBody = QJsonDocument::fromJson(manager.requestBodies.at(1)).object();
    QCOMPARE(probeBody.value(QStringLiteral("max_tokens")).toInt(), 8);
    QCOMPARE(probeBody.value(QStringLiteral("thinking")).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("disabled"));
}

void OpenAiCompatibleClientTest::reportsMissingHttpStatusAsInvalidResponse()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({providerEnvelope(QByteArray("provider-body-secret")),
                             0,
                             QNetworkReply::NoError,
                             true,
                             false});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 4096});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::InvalidResponse);
    QCOMPARE(error.httpStatus, 0);
    verifySanitized(error);
}

void OpenAiCompatibleClientTest::enforcesWireLimitWithSanitizedFailure()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    StubNetworkAccessManager manager;
    manager.enqueueResponse({providerEnvelope(QByteArray("provider-body-secret"))});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 4});

    QVERIFY(failureSpy.wait(500));
    const AiClientError error = errorAt(failureSpy);
    QCOMPARE(error.kind, AiErrorKind::InvalidResponse);
    verifySanitized(error);
    QTest::qWait(25);
    QCOMPARE(failureSpy.count(), 1);
}

void OpenAiCompatibleClientTest::handlesChunkedBoundaryAndCumulativeOverflowOnce()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    const QByteArray envelope = providerEnvelope(QByteArray("provider-body-secret"));
    const qsizetype firstBreak = envelope.size() / 3;
    const qsizetype secondBreak = (envelope.size() * 2) / 3;
    const QVector<QByteArray> chunks{
        envelope.first(firstBreak),
        envelope.sliced(firstBreak, secondBreak - firstBreak),
        envelope.sliced(secondBreak),
    };
    StubNetworkAccessManager manager;
    manager.enqueueResponse({{}, 200, QNetworkReply::NoError, true, true, chunks});
    manager.enqueueResponse({{}, 200, QNetworkReply::NoError, true, true, chunks});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  &manager);
    QSignalSpy successSpy(&client, &IAiClient::responseReady);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);
    QSignalSpy transfers(&client, &IAiClient::transferProgress);
    const QUuid boundaryId = QUuid::createUuid();
    const QUuid oversizedId = QUuid::createUuid();

    client.generate({boundaryId, QStringLiteral("request-prompt-secret"), envelope.size()});
    auto *reply = manager.findChild<QNetworkReply *>();
    QVERIFY(reply);
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
    emit reply->socketStartedConnecting();
#endif
#ifndef QT_NO_SSL
    emit reply->encrypted();
#endif
    emit reply->uploadProgress(1, 4);
    emit reply->uploadProgress(4, 4);
    connect(reply, &QNetworkReply::readyRead, this, [reply] {
        emit reply->uploadProgress(4, 4); // late completion cannot move back to waiting
    });
    client.generate({oversizedId,
                     QStringLiteral("request-prompt-secret"),
                     envelope.size() - 1});

    QTRY_COMPARE_WITH_TIMEOUT(successSpy.count() + failureSpy.count(), 2, 500);
    QCOMPARE(successSpy.count(), 1);
    QCOMPARE(failureSpy.count(), 1);
    QCOMPARE(successSpy.constFirst().at(0).toUuid(), boundaryId);
    QCOMPARE(failureSpy.constFirst().at(0).toUuid(), oversizedId);
    using Transfer = IAiClient::Transfer;
    QList<Transfer> observed;
    QList<qint64> sizes;
    for (const auto &event : transfers) {
        const auto stage = event.at(1).value<Transfer>();
        if (event.at(0).toUuid() == oversizedId) {
            QVERIFY(stage != Transfer::Received);
            continue;
        }
        QCOMPARE(event.at(0).toUuid(), boundaryId);
        observed.append(stage);
        if (stage == Transfer::Receiving) sizes.append(event.at(2).toLongLong());
    }
    QList<Transfer> expected{Transfer::Started};
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
    expected.append(Transfer::Connecting);
#endif
#ifndef QT_NO_SSL
    expected.append(Transfer::Encrypted);
#endif
    expected << Transfer::Uploading << Transfer::Sent << Transfer::Receiving
             << Transfer::Receiving << Transfer::Receiving << Transfer::Received;
    QCOMPARE(observed, expected);
    QCOMPARE(sizes, QList<qint64>({firstBreak, secondBreak, envelope.size()}));
    QCOMPARE(errorAt(failureSpy).kind, AiErrorKind::InvalidResponse);
    verifySanitized(errorAt(failureSpy));
    QTest::qWait(25);
    QCOMPARE(successSpy.count() + failureSpy.count(), 2);
}

void OpenAiCompatibleClientTest::failsOnceWhenInjectedManagerIsDestroyed()
{
    EnvironmentVariableGuard apiKey("BLUEPRINT_AI_API_KEY", "api-key-secret");
    auto *manager = new StubNetworkAccessManager;
    manager->enqueueResponse({{}, 200, QNetworkReply::NoError, false, true});
    OpenAiCompatibleClient client(QUrl(QStringLiteral("https://example.invalid/chat")),
                                  QStringLiteral("model"),
                                  manager);
    QSignalSpy failureSpy(&client, &IAiClient::requestFailed);

    client.generate({QUuid::createUuid(), QStringLiteral("request-prompt-secret"), 1024});
    delete manager;

    QTRY_COMPARE_WITH_TIMEOUT(failureSpy.count(), 1, 500);
    QCOMPARE(errorAt(failureSpy).kind, AiErrorKind::Network);
    verifySanitized(errorAt(failureSpy));
    QTest::qWait(25);
    QCOMPARE(failureSpy.count(), 1);
}

QTEST_GUILESS_MAIN(OpenAiCompatibleClientTest)

#include "tst_openai_compatible_client.moc"
