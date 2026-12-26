#include "workspace/runtime_launcher.h"
#include "ai/ai_credential_store.h"

#include "generation/workspace_io.h"
#include "workspace/build_service.h"
#include "workspace/workspace_file_policy.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <filesystem>

namespace {
#ifdef Q_OS_WIN
const QString executableName = QStringLiteral("generated_app.exe");
constexpr auto pathCase = Qt::CaseInsensitive;

// Windows ends the process with one of these codes, before its own code runs,
// when a DLL is missing, does not match or has the wrong architecture.
bool librariesUnavailable(int exitCode)
{
    const auto status = quint32(exitCode);
    return status == 0xC0000135 || status == 0xC0000139 || status == 0xC000007B;
}
#else
const QString executableName = QStringLiteral("generated_app");
constexpr auto pathCase = Qt::CaseSensitive;
bool librariesUnavailable(int) { return false; }
#endif

QString checkedDirectory(const QString &path)
{
    const QString native = QDir::fromNativeSeparators(path);
    if (!QDir::isAbsolutePath(native) || native.split('/').contains("..") || native.contains(QChar::Null))
        return {};
    const QString clean = QDir::cleanPath(native);
#ifdef Q_OS_WIN
    // Exclude UNC/device paths, alternate streams and Win32 name aliases.
    if (clean.mid(1, 2) != ":/" || !WorkspaceFilePolicy::safeRelative(clean.mid(3)))
        return {};
#endif
    const QFileInfo directory(clean);
    if (!directory.isDir() || directory.isRoot()
        || clean.compare(directory.canonicalFilePath(), pathCase) != 0)
        return {};
    return clean;
}

// BuildService also accepts custom targets. A successful library or test build
// is not evidence that an old generated_app in the same directory is current.
bool buildsApplication(const QStringList &arguments)
{
    for (int i = 0; i < arguments.size(); ++i) {
        const auto &argument = arguments.at(i);
        if (argument == "--target" || argument == "-t") {
            if (arguments.value(++i) != "generated_app") return false;
        } else if (argument == "--parallel" || argument == "-j") {
            if (arguments.value(i + 1).toInt() > 0) ++i;
        } else if (argument == "--config") {
            if (arguments.value(++i).isEmpty()) return false;
        } else if (argument != "--verbose" && argument != "--clean-first") {
            return false;
        }
    }
    return true;
}
}

RuntimeLauncher::BuildIssue RuntimeLauncher::checkBuild(const QString &source, const QString &build)
{
    if (source.isEmpty() || build.isEmpty() || QFileInfo(source).fileName() != "generated-project"
        || source.compare(build, pathCase) == 0 || source.startsWith(build + '/', pathCase)
        || build.startsWith(source + '/', pathCase)
        || !WorkspaceIo::checkPath(source, "CMakeLists.txt", nullptr)
        || !QFileInfo(QDir(source).filePath("CMakeLists.txt")).isFile()
        || !WorkspaceIo::checkPath(build, "CMakeCache.txt", nullptr))
        return BuildIssue::Unverified;

    // A multi-config build or a custom output directory can leave a stale
    // executable at the build root. Do not search other directories or guess.
    QFile cache(QDir(build).filePath("CMakeCache.txt"));
    if (!QFileInfo(cache).isFile() || cache.size() > 4 * 1024 * 1024 || !cache.open(QIODevice::ReadOnly))
        return BuildIssue::Unverified;
    bool foundSource = false;
    bool foundProject = false;
    bool unsupportedLayout = false;
    while (!cache.atEnd()) {
        const auto line = cache.readLine().trimmed();
        if (line.startsWith("CMAKE_HOME_DIRECTORY:INTERNAL=")) {
            const auto home = QString::fromUtf8(line.mid(line.indexOf('=') + 1));
            if (foundSource || QDir::fromNativeSeparators(home).compare(source, pathCase) != 0)
                return BuildIssue::Unverified;
            foundSource = true;
        } else if (line.startsWith("CMAKE_PROJECT_NAME:STATIC=")) {
            if (foundProject || line != "CMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint")
                return BuildIssue::Unverified;
            foundProject = true;
        } else if (line.startsWith("CMAKE_CONFIGURATION_TYPES:")
                   || line.startsWith("CMAKE_RUNTIME_OUTPUT_DIRECTORY")
                   || line.startsWith("EXECUTABLE_OUTPUT_PATH:")
                   || line.startsWith("CMAKE_EXECUTABLE_SUFFIX:")
                   || line.startsWith("CMAKE_EXECUTABLE_PREFIX:")) {
            // Only recommend another generator for a cache that belongs to this project.
            const auto equals = line.indexOf('=');
            if (equals < 0 || equals + 1 == line.size())
                return BuildIssue::Unverified;
            unsupportedLayout = true;
        }
    }
    if (!foundSource || !foundProject || cache.error() != QFile::NoError)
        return BuildIssue::Unverified;
    return unsupportedLayout ? BuildIssue::UnsupportedLayout : BuildIssue::None;
}

namespace {
// As in WorkspaceIo, assume a local single-writer workspace. Check links,
// identity and bytes again after the user confirms and immediately before launch.
QByteArray fingerprint(const QString &path)
{
    const QFileInfo binary(path);
    const QString build = binary.absolutePath();
    if (binary.fileName() != executableName || !WorkspaceIo::checkPath(build, executableName, nullptr)
        || !binary.isFile() || !binary.isExecutable()
        || path.compare(binary.canonicalFilePath(), pathCase) != 0)
        return {};
    std::error_code ec;
    if (std::filesystem::hard_link_count(binary.filesystemFilePath(), ec) != 1 || ec)
        return {};
    const auto directoryId = WorkspaceFilePolicy::entryIdentity(build);
    const auto fileId = WorkspaceFilePolicy::entryIdentity(path);
    QFile file(path);
    if (directoryId.isEmpty() || fileId.isEmpty() || !file.open(QIODevice::ReadOnly))
        return {};
    // Refuse scripts even if they have been given the expected executable name.
    const auto prefix = file.peek(4);
    if (prefix.size() != 4 || prefix.startsWith("#!"))
        return {};
#ifdef Q_OS_WIN
    if (!prefix.startsWith("MZ")) return {};
#elif defined(Q_OS_LINUX)
    if (prefix != QByteArrayLiteral("\177ELF")) return {};
#endif
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData((directoryId + '/' + fileId + '/').toUtf8());
    if (!hash.addData(&file) || file.error() != QFile::NoError || file.pos() != binary.size())
        return {};
    return hash.result();
}
}

RuntimeLauncher::RuntimeLauncher(QObject *parent) : QObject(parent) {}

RuntimeLauncher::~RuntimeLauncher()
{
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(3000);
    }
}

void RuntimeLauncher::invalidate()
{
    m_executable.clear();
    m_fingerprint.clear();
    m_buildIssue = BuildIssue::None;
}

bool RuntimeLauncher::recordBuild(const BuildRequest &request, const BuildResult &result, QString *error)
{
    invalidate();
    if (error) error->clear();
    if (isRunning())
        return WorkspaceIo::fail(error, tr("The generated application is already running."));
    if (!result.success || !result.configureStarted || result.configureExitCode != 0
        || !result.buildStarted || result.buildExitCode != 0 || !buildsApplication(request.buildArguments))
        return WorkspaceIo::fail(error, tr("Build the generated application successfully before running it."));
    const auto build = checkedDirectory(request.buildDirectory);
    m_buildIssue = checkBuild(checkedDirectory(request.sourceDirectory), build);
    if (m_buildIssue != BuildIssue::None)
        return WorkspaceIo::fail(error, unavailableReason());
    const QString path = QDir(build).filePath(executableName);
    m_fingerprint = fingerprint(path);
    if (m_fingerprint.isEmpty()) {
        m_buildIssue = BuildIssue::Unverified;
        return WorkspaceIo::fail(error, unavailableReason());
    }
    m_executable = path;
    return true;
}

QString RuntimeLauncher::unavailableReason() const
{
    if (requiresSingleConfigBuild())
        return tr("The editor can only run a single-configuration build with the default output path. Set the generator to Ninja in Advanced settings, choose a new build directory and rebuild.");
    if (m_buildIssue == BuildIssue::Unverified)
        return tr("Could not verify generated_app in the build directory. Rebuild before running.");
    return {};
}

bool RuntimeLauncher::start(QString *error)
{
    if (error) error->clear();
    if (isRunning())
        return WorkspaceIo::fail(error, tr("The generated application is already running."));
    if (m_executable.isEmpty())
        return WorkspaceIo::fail(error, tr("Build the generated application successfully before running it."));
    if (fingerprint(m_executable) != m_fingerprint) {
        invalidate();
        return WorkspaceIo::fail(error, tr("The built application changed. Rebuild before running."));
    }

    m_process = new QProcess(this);
    m_stopping = false;
    m_stdout = QStringDecoder(QStringDecoder::Utf8);
    m_stderr = QStringDecoder(QStringDecoder::Utf8);
    // Strip the environment key as in BuildService. This is not a sandbox:
    // the same Windows user can still read that user's generic credentials.
    const auto environment = AiCredentialStore::childEnvironment(QProcessEnvironment::systemEnvironment());
    m_process->setProcessEnvironment(environment);
    m_process->setWorkingDirectory(QFileInfo(m_executable).absolutePath());
    m_process->setStandardInputFile(QProcess::nullDevice());
    connect(m_process, &QProcess::started, this, [this] {
        if (m_stopping) terminateProcess();
    });
    connect(m_process, &QProcess::readyReadStandardOutput, this, [this] {
        const QString text = m_stdout(m_process->readAllStandardOutput());
        if (!text.isEmpty()) emit standardOutput(text);
    });
    connect(m_process, &QProcess::readyReadStandardError, this, [this] {
        const QString text = m_stderr(m_process->readAllStandardError());
        if (!text.isEmpty()) emit standardError(text);
    });
    connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        finish(code, status == QProcess::CrashExit, librariesUnavailable(code)
            ? tr("The generated application could not load Qt or another library. Add the bin folders of the Qt kit and compiler used for this build to PATH, restart the editor, then build and run again.")
            : QString());
    });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError reason) {
        if (reason == QProcess::FailedToStart)
            finish(-1, false, tr("Could not start the generated application: %1").arg(m_process->errorString()));
    });
    m_process->start(m_executable);
    return true;
}

void RuntimeLauncher::stop()
{
    if (!m_process || m_stopping) return;
    m_stopping = true;
    if (m_process->state() == QProcess::Running)
        terminateProcess();
}

void RuntimeLauncher::terminateProcess()
{
    // Bind escalation to this process, never to a later run.
    auto *process = m_process;
    QTimer::singleShot(1500, process, [process] {
        if (process->state() != QProcess::NotRunning) process->kill();
    });
    process->terminate();
}

void RuntimeLauncher::finish(int exitCode, bool crashed, const QString &error)
{
    const bool stopped = m_stopping;
    const QString output = m_stdout(m_process->readAllStandardOutput());
    const QString diagnostic = m_stderr(m_process->readAllStandardError());
    QPointer<RuntimeLauncher> self(this);
    if (!output.isEmpty()) emit standardOutput(output);
    if (!self) return;
    if (!diagnostic.isEmpty()) emit standardError(diagnostic);
    if (!self) return;
    m_process->disconnect(this);
    m_process->deleteLater();
    m_process = nullptr;
    emit finished(exitCode, crashed && !stopped, stopped, error);
}
