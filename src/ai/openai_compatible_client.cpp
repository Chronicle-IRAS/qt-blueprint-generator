#include "ai/openai_compatible_client.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QVariant>

#include <limits>
#include <utility>

namespace {

constexpr auto DefaultNetworkTimeout = std::chrono::seconds(30);

AiClientError clientError(AiErrorKind kind, int httpStatus = 0)
{
    QString safeMessage;
    switch (kind) {
    case AiErrorKind::InvalidConfiguration:
        safeMessage = QStringLiteral("AI configuration is invalid");
        break;
    case AiErrorKind::CredentialUnavailable:
        safeMessage = QStringLiteral("AI API credential is unavailable");
        break;
    case AiErrorKind::Network:
        safeMessage = QStringLiteral("AI network request failed");
        break;
    case AiErrorKind::Timeout:
        safeMessage = QStringLiteral("AI request timed out");
        break;
    case AiErrorKind::Authentication:
        safeMessage = QStringLiteral("AI provider authentication failed");
        break;
    case AiErrorKind::PaymentRequired:
        safeMessage = QStringLiteral("AI provider payment is required");
        break;
    case AiErrorKind::EndpointNotFound:
        safeMessage = QStringLiteral("AI endpoint was not found");
        break;
    case AiErrorKind::ModelNotFound:
        safeMessage = QStringLiteral("AI model was not found");
        break;
    case AiErrorKind::RateLimited:
        safeMessage = QStringLiteral("AI provider rate limit was reached");
        break;
    case AiErrorKind::InvalidResponse:
        safeMessage = QStringLiteral("AI provider returned an invalid response");
        break;
    case AiErrorKind::ProviderUnavailable:
        safeMessage = QStringLiteral("AI provider is unavailable");
        break;
    case AiErrorKind::Unknown:
        safeMessage = QStringLiteral("AI request failed");
        break;
    }
    return {kind, httpStatus, safeMessage};
}

bool parseProviderResponse(const QByteArray &body, QByteArray &modelResponse)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return false;
    }

    const QJsonValue choicesValue = document.object().value(QStringLiteral("choices"));
    if (!choicesValue.isArray()) {
        return false;
    }
    const QJsonArray choices = choicesValue.toArray();
    if (choices.isEmpty() || !choices.at(0).isObject()) {
        return false;
    }

    const QJsonValue messageValue =
        choices.at(0).toObject().value(QStringLiteral("message"));
    if (!messageValue.isObject()) {
        return false;
    }

    const QJsonValue contentValue =
        messageValue.toObject().value(QStringLiteral("content"));
    if (!contentValue.isString()) {
        return false;
    }

    modelResponse = contentValue.toString().toUtf8();
    return true;
}

bool includesKey(const QString &text, const QString &key)
{
    if (text.contains(key)) return true;
    // A blueprint property edit may carry one more string literal in
    // valueLiteral. Decode it once. Never recursively interpret user code.
    if (!text.contains(QLatin1Char('\\'))) return false;
    const auto literal = text.trimmed();
    if (!literal.startsWith(QLatin1Char('"')) || !literal.endsWith(QLatin1Char('"')))
        return false;
    const auto values = QJsonDocument::fromJson('[' + literal.toUtf8() + ']').array();
    return values.size() == 1 && values.first().isString() && values.first().toString().contains(key);
}

// A chat response contains a second JSON document. A JSON escape inside
// that document may become the original key only when generation parses
// the model output. Inspect all decoded keys and values at this boundary.
bool containsCredential(const QJsonValue &value, const QString &key)
{
    if (value.isString()) return includesKey(value.toString(), key);
    if (value.isArray()) {
        const auto array = value.toArray();
        for (const auto &item : array)
            if (containsCredential(item, key)) return true;
    } else if (value.isObject()) {
        const auto object = value.toObject();
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
            if (includesKey(it.key(), key) || containsCredential(it.value(), key)) return true;
    }
    return false;
}

bool echoesCredential(const QByteArray &response, const QByteArray &key)
{
    if (response.contains(key)) return true;
    if (!response.contains('\\')) return false;
    QByteArray json = response.trimmed();
    if (json.startsWith("```") && json.endsWith("```")) {
        const auto firstLine = json.indexOf('\n');
        if (firstLine >= 0 && firstLine + 4 <= json.size())
            json = json.mid(firstLine + 1, json.size() - firstLine - 4);
    }
    const auto document = QJsonDocument::fromJson(json);
    const auto secret = QString::fromLatin1(key);
    return document.isArray() ? containsCredential(document.array(), secret)
                              : containsCredential(document.object(), secret);
}

bool hasTrustedMissingModelCode(const QByteArray &body)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return false;
    }
    const QJsonValue errorValue = document.object().value(QStringLiteral("error"));
    if (!errorValue.isObject()) {
        return false;
    }
    const QJsonValue codeValue = errorValue.toObject().value(QStringLiteral("code"));
    if (!codeValue.isString()) {
        return false;
    }
    const QString code = codeValue.toString().toLower();
    return code == QStringLiteral("model_not_found")
           || code == QStringLiteral("invalid_model")
           || code == QStringLiteral("model_not_exist");
}

AiClientError httpError(int status, const QByteArray &body)
{
    if (status == 401 || status == 403) {
        return clientError(AiErrorKind::Authentication, status);
    }
    if (status == 402) {
        return clientError(AiErrorKind::PaymentRequired, status);
    }
    if (status == 429) {
        return clientError(AiErrorKind::RateLimited, status);
    }
    if (status == 408) {
        return clientError(AiErrorKind::Timeout, status);
    }
    if ((status == 400 || status == 404) && hasTrustedMissingModelCode(body)) {
        return clientError(AiErrorKind::ModelNotFound, status);
    }
    if (status == 404) {
        return clientError(AiErrorKind::EndpointNotFound, status);
    }
    if (status >= 500 && status < 600) {
        return clientError(AiErrorKind::ProviderUnavailable, status);
    }
    return clientError(AiErrorKind::Unknown, status);
}

bool validEndpoint(const QUrl &endpoint)
{
    return endpoint.isValid() && endpoint.scheme().compare(QStringLiteral("https"),
                                                            Qt::CaseInsensitive)
                                       == 0
           && !endpoint.host().isEmpty() && endpoint.userInfo().isEmpty()
           && !endpoint.authority(QUrl::FullyEncoded).contains(QLatin1Char('@'))
           && !endpoint.hasQuery() && !endpoint.hasFragment();
}

} // namespace

OpenAiCompatibleClient::OpenAiCompatibleClient(const QUrl &endpoint,
                                               const QString &model,
                                               QObject *parent)
    : IAiClient(parent)
    , m_endpoint(endpoint)
    , m_model(model)
    , m_networkAccessManager(new QNetworkAccessManager(this))
    , m_requestTimeout(DefaultNetworkTimeout)
{
}

OpenAiCompatibleClient::OpenAiCompatibleClient(const QUrl &endpoint,
                                               const QString &model,
                                               QNetworkAccessManager *networkAccessManager,
                                               QObject *parent)
    : OpenAiCompatibleClient(endpoint,
                             model,
                             networkAccessManager,
                             DefaultNetworkTimeout,
                             parent)
{
}

OpenAiCompatibleClient::OpenAiCompatibleClient(const QUrl &endpoint,
                                               const QString &model,
                                               QNetworkAccessManager *networkAccessManager,
                                               std::chrono::milliseconds requestTimeout,
                                               QObject *parent)
    : IAiClient(parent)
    , m_endpoint(endpoint)
    , m_model(model)
    , m_networkAccessManager(networkAccessManager)
    , m_requestTimeout(requestTimeout)
{
}

OpenAiCompatibleClient::~OpenAiCompatibleClient()
{
    const QList<QNetworkReply *> replies = m_pending.keys();
    for (QNetworkReply *reply : replies) {
        PendingResponse pending;
        takePending(reply, pending);
        disconnect(reply, nullptr, this, nullptr);
        reply->abort();
        reply->deleteLater();
    }
}

void OpenAiCompatibleClient::setCredentialSource(AiCredentialSource source,
                                                   AiCredentialStore &store,
                                                   std::optional<QByteArray> testKey)
{
    m_source = source;
    m_credentials = &store;
    m_testKey = std::move(testKey);
}

void OpenAiCompatibleClient::generate(const AiRequest &request)
{
    if (request.requestId.isNull()) {
        failLater(request.requestId, clientError(AiErrorKind::InvalidConfiguration));
        return;
    }
    if (request.maxWireResponseBytes < 0) {
        failLater(request.requestId, clientError(AiErrorKind::InvalidConfiguration));
        return;
    }
    if (m_requestTimeout.count() <= 0) {
        failLater(request.requestId, clientError(AiErrorKind::InvalidConfiguration));
        return;
    }
    if (!validEndpoint(m_endpoint)) {
        failLater(request.requestId, clientError(AiErrorKind::InvalidConfiguration));
        return;
    }
    if (m_model.isEmpty() || m_model != m_model.trimmed()) {
        failLater(request.requestId, clientError(AiErrorKind::InvalidConfiguration));
        return;
    }
    if (m_networkAccessManager.isNull()) {
        failLater(request.requestId, clientError(AiErrorKind::Network));
        return;
    }
    if (request.maxTokens.has_value() && *request.maxTokens <= 0) {
        failLater(request.requestId, clientError(AiErrorKind::InvalidConfiguration));
        return;
    }

    const auto testKey = std::exchange(m_testKey, std::nullopt);
    const QByteArray apiKey = testKey ? AiCredentialStore::normalizedKey(*testKey)
                                      : m_credentials->key(m_source, m_endpoint);
    if (apiKey.isEmpty()) {
        failLater(request.requestId, clientError(AiErrorKind::CredentialUnavailable));
        return;
    }

    QNetworkRequest networkRequest(m_endpoint);
    networkRequest.setHeader(QNetworkRequest::ContentTypeHeader,
                             QStringLiteral("application/json"));
    networkRequest.setRawHeader("Authorization", QByteArray("Bearer ") + apiKey);
    networkRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                QNetworkRequest::ManualRedirectPolicy);
    networkRequest.setMaximumRedirectsAllowed(0);
    networkRequest.setTransferTimeout(m_requestTimeout);

    QJsonObject requestBody{
        {QStringLiteral("model"), m_model},
        {QStringLiteral("messages"),
         QJsonArray{QJsonObject{
             {QStringLiteral("role"), QStringLiteral("user")},
             {QStringLiteral("content"), request.prompt},
         }}},
        {QStringLiteral("stream"), false},
    };
    if (request.maxTokens.has_value()) {
        requestBody.insert(QStringLiteral("max_tokens"), *request.maxTokens);
    }
    if (request.disableThinking.has_value()) {
        requestBody.insert(QStringLiteral("thinking"),
                           QJsonObject{{QStringLiteral("type"),
                                        *request.disableThinking
                                            ? QStringLiteral("disabled")
                                            : QStringLiteral("enabled")}});
    }
    QNetworkReply *reply =
        m_networkAccessManager->post(networkRequest,
                                     QJsonDocument(requestBody).toJson(QJsonDocument::Compact));

    PendingResponse pending;
    pending.requestId = request.requestId;
    pending.credential = apiKey;
    pending.maxBytes = request.maxWireResponseBytes;
    pending.deadlineTimer = new QTimer(this);
    pending.deadlineTimer->setSingleShot(true);
    m_pending.insert(reply, std::move(pending));
    if (request.maxWireResponseBytes < std::numeric_limits<qint64>::max()) {
        reply->setReadBufferSize(request.maxWireResponseBytes + 1);
    }

    // Qt may deliver upload completion after readyRead. Never regress from a
    // response to waiting, and do not infer a TLS handshake on pooled sockets.
    const auto advance = [this, reply](Transfer stage) {
        auto it = m_pending.find(reply);
        if (it == m_pending.end() || stage <= it->stage) return;
        it->stage = stage;
        const auto id = it->requestId;
        emit transferProgress(id, stage, 0);
    };
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
    connect(reply, &QNetworkReply::socketStartedConnecting, this, [advance] { advance(Transfer::Connecting); });
    connect(reply, &QNetworkReply::requestSent, this, [advance] { advance(Transfer::Sent); });
#endif
#ifndef QT_NO_SSL
    connect(reply, &QNetworkReply::encrypted, this, [advance] { advance(Transfer::Encrypted); });
#endif
    connect(reply, &QNetworkReply::uploadProgress, this, [advance](qint64 sent, qint64 total) {
        if (sent > 0) advance(sent == total ? Transfer::Sent : Transfer::Uploading);
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() { readAvailable(reply); });
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { finish(reply); });
    connect(reply, &QObject::destroyed, this, [this, reply]() {
        failPending(reply, clientError(AiErrorKind::Network), false);
    });
    QTimer *deadlineTimer = m_pending.value(reply).deadlineTimer;
    connect(deadlineTimer, &QTimer::timeout, this, [this, reply]() {
        failPending(reply, clientError(AiErrorKind::Timeout), true);
    });
    deadlineTimer->start(m_requestTimeout);
    emit transferProgress(request.requestId, Transfer::Started, 0);
}

void OpenAiCompatibleClient::failLater(const QUuid &requestId, const AiClientError &error)
{
    QTimer::singleShot(0, this, [this, requestId, error]() {
        emit requestFailed(requestId, error);
    });
}

bool OpenAiCompatibleClient::appendWithinLimit(PendingResponse &pending,
                                               const QByteArray &chunk) const
{
    const qint64 chunkSize = chunk.size();
    const qint64 currentSize = pending.body.size();
    if (chunkSize > pending.maxBytes || currentSize > pending.maxBytes - chunkSize) {
        return false;
    }
    pending.body.append(chunk);
    return true;
}

bool OpenAiCompatibleClient::takePending(QNetworkReply *reply, PendingResponse &pending)
{
    auto pendingIt = m_pending.find(reply);
    if (pendingIt == m_pending.end()) {
        return false;
    }
    pending = std::move(pendingIt.value());
    m_pending.erase(pendingIt);
    if (pending.deadlineTimer != nullptr) {
        pending.deadlineTimer->stop();
        pending.deadlineTimer->deleteLater();
        pending.deadlineTimer = nullptr;
    }
    return true;
}

void OpenAiCompatibleClient::failPending(QNetworkReply *reply,
                                         const AiClientError &error,
                                         bool abortReply)
{
    PendingResponse pending;
    if (!takePending(reply, pending)) {
        return;
    }
    if (abortReply) {
        const QPointer<OpenAiCompatibleClient> clientGuard(this);
        reply->abort();
        if (clientGuard.isNull()) {
            return;
        }
    }
    emit requestFailed(pending.requestId, error);
}

void OpenAiCompatibleClient::readAvailable(QNetworkReply *reply)
{
    auto pendingIt = m_pending.find(reply);
    if (pendingIt == m_pending.end()) {
        reply->readAll();
        return;
    }

    const auto chunk = reply->readAll();
    if (chunk.isEmpty()) return;
    if (appendWithinLimit(pendingIt.value(), chunk)) {
        pendingIt->stage = Transfer::Receiving;
        const auto id = pendingIt->requestId;
        emit transferProgress(id, Transfer::Receiving, pendingIt->body.size());
        return;
    }

    failPending(reply,
                clientError(AiErrorKind::InvalidResponse),
                true);
}

void OpenAiCompatibleClient::finish(QNetworkReply *reply)
{
    reply->deleteLater();
    auto pendingIt = m_pending.find(reply);
    if (pendingIt == m_pending.end()) {
        return;
    }

    if (!appendWithinLimit(pendingIt.value(), reply->readAll())) {
        failPending(reply,
                    clientError(AiErrorKind::InvalidResponse),
                    false);
        return;
    }

    PendingResponse pending;
    takePending(reply, pending);

    const QVariant statusValue =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    if (reply->error() == QNetworkReply::TimeoutError
        || (reply->error() == QNetworkReply::OperationCanceledError
            && !statusValue.isValid())) {
        emit requestFailed(pending.requestId, clientError(AiErrorKind::Timeout));
        return;
    }
    if (reply->error() != QNetworkReply::NoError) {
        if (statusValue.isValid()) {
            const int status = statusValue.toInt();
            if (status < 200 || status >= 300) {
                emit requestFailed(pending.requestId, httpError(status, pending.body));
                return;
            }
        }
        emit requestFailed(pending.requestId, clientError(AiErrorKind::Network));
        return;
    }

    if (!statusValue.isValid()) {
        emit requestFailed(pending.requestId, clientError(AiErrorKind::InvalidResponse));
        return;
    }
    const int status = statusValue.toInt();
    if (status < 200 || status >= 300) {
        emit requestFailed(pending.requestId, httpError(status, pending.body));
        return;
    }

    const QPointer<OpenAiCompatibleClient> guard(this);
    emit transferProgress(pending.requestId, Transfer::Received, pending.body.size());
    if (!guard) return;
    QByteArray modelResponse;
    if (!parseProviderResponse(pending.body, modelResponse)) {
        emit requestFailed(pending.requestId,
                           clientError(AiErrorKind::InvalidResponse, status));
        return;
    }

    // Check the key used for this request, even if it was replaced in flight.
    if (echoesCredential(modelResponse, pending.credential)) {
        emit requestFailed(pending.requestId, clientError(AiErrorKind::InvalidResponse, status));
        return;
    }
    emit responseReady(pending.requestId, modelResponse);
}
