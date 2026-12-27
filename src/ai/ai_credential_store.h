#pragma once

#include "ai/ai_provider_settings.h"

#include <QByteArray>
#include <QProcessEnvironment>
#include <optional>

// One credential per source, never copied into a generation plan or QSettings.
// The editor uses this service on its GUI thread. OS storage is scoped by app.
class AiCredentialStore
{
public:
    struct Status {
        bool present = false;
        bool invalid = false;
        QString origin;
        unsigned long error = 0;
    };
    enum class Failure { None, InvalidKey, Storage, Settings, Rollback };
    struct SaveResult {
        Failure failure = Failure::None;
        unsigned long error = 0;
    };

    explicit AiCredentialStore(QString windowsTarget);
    virtual ~AiCredentialStore() = default;
    static AiCredentialStore &instance();
    static QByteArray normalizedKey(const QByteArray &input);
    static QString origin(const QUrl &endpoint);
    static QProcessEnvironment childEnvironment(QProcessEnvironment environment);

    Status status(AiCredentialSource source) const;
    QByteArray key(AiCredentialSource source, const QUrl &endpoint) const;

    // No edit keeps a stored key. An explicitly empty edit clears it.
    SaveResult save(QSettings &settings, const AiProviderSettings &provider,
                    const std::optional<QByteArray> &edit);

protected:
    struct Entry {
        QString origin;
        QByteArray key;
    };
    virtual unsigned long readWindows(std::optional<Entry> &out) const;
    virtual unsigned long writeWindows(const std::optional<Entry> &entry);

private:
    unsigned long read(AiCredentialSource source, std::optional<Entry> &out) const;
    QString m_target;
    std::optional<Entry> m_session;
};
