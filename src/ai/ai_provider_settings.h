#pragma once

#include <QString>
#include <QUrl>

class QSettings;

enum class AiCredentialSource
{
    Unknown,
    Environment,
    WindowsCredential,
    Session,
};

struct AiProviderSettings
{
    QString providerId = QStringLiteral("openai-compatible");
    QUrl endpoint = QUrl(QStringLiteral("https://api.deepseek.com/chat/completions"));
    QString model = QStringLiteral("deepseek-flash");
    AiCredentialSource credentialSource = AiCredentialSource::Environment;

    QString credentialSourceId() const;
    static AiCredentialSource sourceFromId(const QString &source);
    bool validate(QString *errorMessage = nullptr) const;
    QString displayOrigin() const;
    bool credentialAvailable() const;
    // QSettings status is sticky after a backend error. Destroy and recreate the
    // QSettings object before retrying save() after such an error.
    bool save(QSettings &settings, QString *errorMessage = nullptr) const;

    static AiProviderSettings load(const QSettings &settings);
};
