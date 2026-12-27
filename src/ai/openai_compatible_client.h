#pragma once

#include "ai/ai_client.h"
#include "ai/ai_credential_store.h"

#include <QHash>
#include <QPointer>
#include <QUrl>

#include <chrono>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

class OpenAiCompatibleClient final : public IAiClient
{
public:
    explicit OpenAiCompatibleClient(const QUrl &endpoint,
                                    const QString &model,
                                    QObject *parent = nullptr);
    OpenAiCompatibleClient(const QUrl &endpoint,
                           const QString &model,
                           QNetworkAccessManager *networkAccessManager,
                           QObject *parent = nullptr);
    OpenAiCompatibleClient(const QUrl &endpoint,
                           const QString &model,
                           QNetworkAccessManager *networkAccessManager,
                           std::chrono::milliseconds requestTimeout,
                           QObject *parent = nullptr);
    ~OpenAiCompatibleClient() override;

    // The store must outlive the client. A connection test can supply a
    // one-request override (including an explicitly empty, cleared draft).
    void setCredentialSource(AiCredentialSource source,
                             AiCredentialStore &store = AiCredentialStore::instance(),
                             std::optional<QByteArray> testKey = std::nullopt);
    void generate(const AiRequest &request) override;

private:
    struct PendingResponse
    {
        QUuid requestId;
        qint64 maxBytes = 0;
        Transfer stage = Transfer::Started;
        QByteArray body;
        QByteArray credential;
        QTimer *deadlineTimer = nullptr;
    };

    void failLater(const QUuid &requestId, const AiClientError &error);
    void failPending(QNetworkReply *reply,
                     const AiClientError &error,
                     bool abortReply);
    void readAvailable(QNetworkReply *reply);
    void finish(QNetworkReply *reply);
    bool takePending(QNetworkReply *reply, PendingResponse &pending);
    bool appendWithinLimit(PendingResponse &pending, const QByteArray &chunk) const;

    AiCredentialSource m_source = AiCredentialSource::Environment;
    AiCredentialStore *m_credentials = &AiCredentialStore::instance();
    std::optional<QByteArray> m_testKey;
    QUrl m_endpoint;
    QString m_model;
    QPointer<QNetworkAccessManager> m_networkAccessManager;
    std::chrono::milliseconds m_requestTimeout;
    QHash<QNetworkReply *, PendingResponse> m_pending;
};
