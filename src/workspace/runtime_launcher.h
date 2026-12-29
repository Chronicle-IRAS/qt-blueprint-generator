#pragma once

#include "workspace/build_environment.h"

#include <QByteArray>
#include <QObject>
#include <QProcessEnvironment>
#include <QString>
#include <QStringConverter>
#include <optional>

struct BuildRequest;
struct BuildResult;
class QProcess;

// The editor owns the build context and invalidates this in-memory record
// when it changes. Recording a successful build never starts a process.
class RuntimeLauncher final : public QObject
{
    Q_OBJECT

public:
    explicit RuntimeLauncher(QObject *parent = nullptr);
    ~RuntimeLauncher() override;

    // Trusted kits come from explicit UI settings or a completed environment
    // detection. Only a kit listed here may supply the development runtime
    // PATH and plugin directory for a cached Qt6_DIR.
    void setTrustedEnvironment(const BuildEnvironmentSnapshot &snapshot,
                               const QString &explicitQtPrefix = {});
    bool recordBuild(const BuildRequest &request, const BuildResult &result, QString *error = nullptr);
    void invalidate();
    QByteArray executableDigest() const { return m_digest; }
    bool matchesRecordedBuild() const;
    QString executablePath() const { return m_executable; }
    // Why the last successful build cannot be started from the editor.
    QString unavailableReason() const { return m_unavailableReason; }
    bool requiresSingleConfigBuild() const { return m_buildIssue == BuildIssue::UnsupportedLayout; }
    bool isRunning() const { return m_process != nullptr; }
    bool start(QString *error = nullptr);
    void stop();

    const std::optional<QtKitInfo> &trustedQtKit() const { return m_qtKit; }
    QString trustedMinGWCompiler() const { return m_trustedMinGWCompiler; }
    QString buildDirectory() const { return m_buildDirectory; }
    QString buildConfiguration() const { return m_configuration; }
    bool hasRuntimeEnvironment() const { return m_hasRuntimeEnvironment; }

signals:
    void standardOutput(const QString &text);
    void standardError(const QString &text);
    void finished(int exitCode, bool crashed, bool stopped, const QString &error);

private:
    enum class BuildIssue { None, Unverified, UnsupportedLayout };
    void setUnavailable(BuildIssue issue, const QString &reason);
    void terminateProcess();
    void finish(int exitCode, bool crashed, const QString &error = {});

    QString m_executable;
    QString m_buildDirectory;
    QString m_configuration;
    QString m_trustedMinGWCompiler;
    QByteArray m_fingerprint;
    QByteArray m_digest;
    BuildIssue m_buildIssue = BuildIssue::None;
    QString m_unavailableReason;
    BuildEnvironmentSnapshot m_trustedSnapshot;
    QString m_explicitQtPrefix;
    std::optional<QtKitInfo> m_qtKit;
    QProcessEnvironment m_environment;
    bool m_hasRuntimeEnvironment = false;
    QProcess *m_process = nullptr;
    bool m_stopping = false;
    QStringDecoder m_stdout{QStringDecoder::Utf8};
    QStringDecoder m_stderr{QStringDecoder::Utf8};
};
