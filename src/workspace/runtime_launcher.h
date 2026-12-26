#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringConverter>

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

    bool recordBuild(const BuildRequest &request, const BuildResult &result, QString *error = nullptr);
    void invalidate();
    QString executablePath() const { return m_executable; }
    // Why the last successful build cannot be started from the editor.
    QString unavailableReason() const;
    bool requiresSingleConfigBuild() const { return m_buildIssue == BuildIssue::UnsupportedLayout; }
    bool isRunning() const { return m_process != nullptr; }
    bool start(QString *error = nullptr);
    void stop();

signals:
    void standardOutput(const QString &text);
    void standardError(const QString &text);
    void finished(int exitCode, bool crashed, bool stopped, const QString &error);

private:
    enum class BuildIssue { None, Unverified, UnsupportedLayout };
    static BuildIssue checkBuild(const QString &source, const QString &build);
    void terminateProcess();
    void finish(int exitCode, bool crashed, const QString &error = {});

    QString m_executable;
    QByteArray m_fingerprint;
    BuildIssue m_buildIssue = BuildIssue::None;
    QProcess *m_process = nullptr;
    bool m_stopping = false;
    QStringDecoder m_stdout{QStringDecoder::Utf8};
    QStringDecoder m_stderr{QStringDecoder::Utf8};
};
