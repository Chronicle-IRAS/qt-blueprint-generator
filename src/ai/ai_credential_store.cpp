#include "ai/ai_credential_store.h"

#include <QCoreApplication>
#include <QSettings>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <wincred.h>
#endif

AiCredentialStore::AiCredentialStore(QString windowsTarget)
    : m_target(std::move(windowsTarget))
{
}

AiCredentialStore &AiCredentialStore::instance()
{
    static AiCredentialStore store(QCoreApplication::organizationName() + QLatin1Char('/')
                                   + QCoreApplication::applicationName() + QStringLiteral("/AI"));
    return store;
}

QByteArray AiCredentialStore::normalizedKey(const QByteArray &input)
{
    const QByteArray key = input.trimmed();
    if (key.isEmpty() || key.size() > 2048) return {};
    for (unsigned char ch : key) {
        if (ch < 0x21 || ch > 0x7e) return {};
    }
    return key;
}

QString AiCredentialStore::origin(const QUrl &endpoint)
{
    if (!endpoint.isValid() || endpoint.scheme() != QStringLiteral("https")
        || endpoint.host().isEmpty() || !endpoint.userInfo().isEmpty()) {
        return {};
    }
    QUrl result;
    result.setScheme(endpoint.scheme());
    result.setHost(endpoint.host());
    if (endpoint.port(443) != 443) result.setPort(endpoint.port());
    return result.toString(QUrl::FullyEncoded);
}

QProcessEnvironment AiCredentialStore::childEnvironment(QProcessEnvironment environment)
{
    const auto variable = QStringLiteral("BLUEPRINT_AI_API_KEY");
    const QString key = environment.value(variable).trimmed();
    environment.remove(variable);
    if (key.isEmpty()) return environment;
    // Shell profiles may have assigned the same key to another variable.
    // Match only whole values, never a short substring of PATH or compiler
    // options. Do not fetch OS or session credentials to start a process.
    for (const auto &name : environment.keys()) {
        if (environment.value(name).trimmed() == key)
            environment.remove(name);
    }
    return environment;
}

unsigned long AiCredentialStore::readWindows(std::optional<Entry> &out) const
{
#ifdef Q_OS_WIN
    const auto target = m_target.toStdWString();
    PCREDENTIALW stored = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &stored)) {
        const DWORD error = GetLastError();
        return error == ERROR_NOT_FOUND ? 0 : error;
    }
    out = Entry{QString::fromWCharArray(stored->UserName),
                QByteArray(reinterpret_cast<const char *>(stored->CredentialBlob),
                           stored->CredentialBlobSize)};
    if (stored->CredentialBlobSize)
        SecureZeroMemory(stored->CredentialBlob, stored->CredentialBlobSize);
    CredFree(stored);
    return 0;
#else
    Q_UNUSED(out);
    return 50; // ERROR_NOT_SUPPORTED
#endif
}

unsigned long AiCredentialStore::writeWindows(const std::optional<Entry> &entry)
{
#ifdef Q_OS_WIN
    auto target = m_target.toStdWString();
    if (!entry) {
        if (CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0)) return 0;
        const DWORD error = GetLastError();
        return error == ERROR_NOT_FOUND ? 0 : error;
    }
    auto server = entry->origin.toStdWString();
    CREDENTIALW record{};
    record.Type = CRED_TYPE_GENERIC;
    record.TargetName = target.data();
    record.UserName = server.data();
    record.CredentialBlobSize = static_cast<DWORD>(entry->key.size());
    record.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char *>(entry->key.constData()));
    record.Persist = CRED_PERSIST_LOCAL_MACHINE;
    return CredWriteW(&record, 0) ? 0 : GetLastError();
#else
    Q_UNUSED(entry);
    return 50;
#endif
}

unsigned long AiCredentialStore::read(AiCredentialSource source, std::optional<Entry> &out) const
{
    out.reset();
    switch (source) {
    case AiCredentialSource::Environment:
        if (!qEnvironmentVariableIsEmpty("BLUEPRINT_AI_API_KEY"))
            out = Entry{{}, qEnvironmentVariable("BLUEPRINT_AI_API_KEY").toUtf8()};
        break;
    case AiCredentialSource::Session:
        out = m_session;
        break;
    case AiCredentialSource::WindowsCredential:
        return readWindows(out);
    case AiCredentialSource::Unknown:
        break;
    }
    return 0;
}

AiCredentialStore::Status AiCredentialStore::status(AiCredentialSource source) const
{
    std::optional<Entry> entry;
    Status state;
    state.error = read(source, entry);
    if (state.error || !entry) return state;
    state.present = true;
    state.invalid = normalizedKey(entry->key).isEmpty();
    if (source != AiCredentialSource::Environment) {
        // Only display an origin created by this app, never an arbitrary UserName.
        const auto server = origin(QUrl(entry->origin));
        if (server.isEmpty() || server != entry->origin) state.invalid = true;
        else state.origin = server;
    }
    return state;
}

QByteArray AiCredentialStore::key(AiCredentialSource source, const QUrl &endpoint) const
{
    std::optional<Entry> entry;
    if (read(source, entry) || !entry) return {};
    if (source != AiCredentialSource::Environment
        && (entry->origin.isEmpty() || entry->origin != origin(endpoint))) return {};
    return normalizedKey(entry->key);
}

AiCredentialStore::SaveResult AiCredentialStore::save(
    QSettings &settings, const AiProviderSettings &provider, const std::optional<QByteArray> &edit)
{
    if (!provider.validate() || settings.status() != QSettings::NoError)
        return {Failure::Settings};

    const auto source = provider.credentialSource;
    if (source == AiCredentialSource::Environment && (edit || status(source).invalid))
        return {Failure::InvalidKey};
    std::optional<Entry> replacement;
    if (edit && !edit->isEmpty()) {
        const QByteArray key = normalizedKey(*edit);
        if (key.isEmpty()) return {Failure::InvalidKey};
        replacement = Entry{origin(provider.endpoint), key};
    }

    // Read the pre-image immediately before writing. A failed settings sync
    // rolls back both its own fields and this Windows operation. A session
    // edit cannot fail and is committed only after the settings sync succeeds.
    std::optional<Entry> before;
    if (source == AiCredentialSource::WindowsCredential) {
        if (const auto code = readWindows(before)) return {Failure::Storage, code};
        if (edit) {
            if (const auto code = writeWindows(replacement)) return {Failure::Storage, code};
        }
    }
    if (!provider.save(settings)) {
        if (source == AiCredentialSource::WindowsCredential && edit) {
            if (const auto code = writeWindows(before)) return {Failure::Rollback, code};
        }
        return {Failure::Settings};
    }
    if (source == AiCredentialSource::Session && edit)
        m_session = std::move(replacement);
    return {};
}
