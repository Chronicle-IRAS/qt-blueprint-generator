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
    QString unavailableReason() const { return m_unavailable ? tr(m_unavailable) : QString(); }
    bool isRunning() const { return m_process != nullptr; }
    bool start(QString *error = nullptr);
    void stop();

signals:
    void standardOutput(const QString &text);
    void standardError(const QString &text);
    void finished(int exitCode, bool crashed, bool stopped, const QString &error);

private:
    void terminateProcess();
    void finish(int exitCode, bool crashed, const QString &error = {});

    QString m_executable;
    QByteArray m_fingerprint;
    const char *m_unavailable = nullptr;
    QProcess *m_process = nullptr;
    bool m_stopping = false;
    QStringDecoder m_stdout{QStringDecoder::Utf8};
    QStringDecoder m_stderr{QStringDecoder::Utf8};
};
