#pragma once

#include "workspace/build_environment.h"

#include <QObject>
#include <QProcessEnvironment>
#include <QString>
#include <QStringConverter>

class QProcess;

struct DeployRequest
{
    QByteArray expectedDigest; // SHA-256 captured when the successful build was recorded.
    QString executablePath;   // Verified generated_app(.exe) from the build directory.
    QString sourceDirectory;  // <workspace>/generated-project used to configure the build.
    QString buildDirectory;   // Build root whose CMakeCache.txt records Qt6_DIR.
    QString targetDirectory;  // New or empty directory that receives the deployment.
    QtKitInfo qtKit;          // Trusted kit matched to the build cache.
    QString buildConfiguration = QStringLiteral("Release");
    QString licenseNotice;    // Optional text written beside the deployed files.
    QString workspaceDirectory; // Optional workspace root containing generated-project.
    QString blueprintDirectory; // Optional blueprint project directory that must not overlap target.
    QString trustedMinGWCompiler; // Validated by RuntimeLauncher when this build was recorded.
};

struct DeployResult
{
    bool success = false;
    QString targetDirectory;
    QString error;
    QString standardOutput;
    QString standardError;
};

Q_DECLARE_METATYPE(DeployResult)

// Copies a verified generated application into a new directory and runs the
// windeployqt matching the trusted Qt6 kit. Never downloads, installs, or
// deletes existing directories; a failed deployment leaves files for review.
class BuildDeployService final : public QObject
{
    Q_OBJECT

public:
    explicit BuildDeployService(QObject *parent = nullptr);
    ~BuildDeployService() override;

    bool start(const DeployRequest &request, QString *error = nullptr);
    bool isRunning() const { return m_running; }
    QString activeTargetDirectory() const { return m_running ? m_request.targetDirectory : QString(); }

    static QString defaultLicenseNotice();
    static QString noticeFileName();

signals:
    void standardOutput(const QString &text);
    void standardError(const QString &text);
    void finished(const DeployResult &result);

private:
    bool validate(const DeployRequest &request, QString *error) const;
    void finish(bool success, const QString &error = {});
    bool collectOutput();

    QProcess *m_process = nullptr;
    DeployRequest m_request;
    DeployResult m_result;
    bool m_running = false;
    QStringDecoder m_stdout{QStringDecoder::Utf8};
    QStringDecoder m_stderr{QStringDecoder::Utf8};
};
