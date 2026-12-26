#pragma once

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QVector>
#include <cstring>
#include <utility>

namespace {
struct StubNetworkResponse
{
    QByteArray body;
    int statusCode = 200;
    QNetworkReply::NetworkError networkError = QNetworkReply::NoError;
    bool finishes = true;
    bool hasStatus = true;
    QVector<QByteArray> chunks;
};

class StubNetworkReply final : public QNetworkReply
{
public:
    StubNetworkReply(QNetworkAccessManager::Operation operation,
                     const QNetworkRequest &request,
                     const StubNetworkResponse &response,
                     QObject *parent)
        : QNetworkReply(parent)
        , m_networkError(response.networkError)
        , m_chunks(response.chunks.isEmpty() ? QVector<QByteArray>{response.body}
                                             : response.chunks)
    {
        setOperation(operation);
        setRequest(request);
        setUrl(request.url());
        if (response.hasStatus) {
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, response.statusCode);
        }
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        if (response.finishes) {
            QTimer::singleShot(0, this, [this]() { complete(); });
        }
    }

    void abort() override
    {
        if (m_completed) {
            return;
        }
        m_completed = true;
        setError(QNetworkReply::OperationCanceledError, QStringLiteral("stub abort secret"));
        setFinished(true);
        emit finished();
    }

    qint64 bytesAvailable() const override
    {
        return (m_body.size() - m_offset) + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        if (m_offset >= m_body.size()) {
            return -1;
        }
        const qint64 bytesToRead = qMin(maxSize, m_body.size() - m_offset);
        std::memcpy(data, m_body.constData() + m_offset, static_cast<size_t>(bytesToRead));
        m_offset += bytesToRead;
        return bytesToRead;
    }

private:
    void complete()
    {
        if (m_completed) {
            return;
        }
        if (m_networkError != QNetworkReply::NoError) {
            setError(m_networkError, QStringLiteral("network secret from reply"));
        }
        for (const QByteArray &chunk : std::as_const(m_chunks)) {
            if (!chunk.isEmpty()) {
                m_body.append(chunk);
                emit readyRead();
            }
            if (m_completed) {
                return;
            }
        }
        m_completed = true;
        setFinished(true);
        emit finished();
    }

    QByteArray m_body;
    QNetworkReply::NetworkError m_networkError = QNetworkReply::NoError;
    QVector<QByteArray> m_chunks;
    qint64 m_offset = 0;
    bool m_completed = false;
};

class StubNetworkAccessManager final : public QNetworkAccessManager
{
public:
    using QNetworkAccessManager::QNetworkAccessManager;

    void enqueueResponse(const StubNetworkResponse &response)
    {
        m_responses.append(response);
    }

    QVector<QNetworkRequest> requests;
    QVector<QByteArray> requestBodies;

protected:
    QNetworkReply *createRequest(Operation operation,
                                 const QNetworkRequest &request,
                                 QIODevice *outgoingData) override
    {
        requests.append(request);
        requestBodies.append(outgoingData == nullptr ? QByteArray{} : outgoingData->readAll());
        const StubNetworkResponse response = m_responses.isEmpty()
                                                 ? StubNetworkResponse{{}, 200,
                                                                       QNetworkReply::NoError,
                                                                       false,
                                                                       true}
                                                 : m_responses.takeFirst();
        return new StubNetworkReply(operation, request, response, this);
    }

private:
    QVector<StubNetworkResponse> m_responses;
};

QByteArray providerEnvelope(const QByteArray &content)
{
    return QJsonDocument(QJsonObject{
                             {QStringLiteral("choices"),
                              QJsonArray{QJsonObject{
                                  {QStringLiteral("message"),
                                   QJsonObject{{QStringLiteral("content"),
                                                QString::fromUtf8(content)}}},
                              }}},
                         })
        .toJson(QJsonDocument::Compact);
}

} // namespace
