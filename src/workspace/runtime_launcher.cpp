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
#include <QRegularExpression>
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

QString pathKey(const QString &path)
{
    const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    return clean.toCaseFolded();
#else
    return clean;
#endif
}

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

// Parse one --config option from the recorded build arguments. Every other
// option must still describe a build of the generated application target.
bool parseApplicationBuild(const QStringList &arguments, QString *configuration, bool *hasConfiguration)
{
    configuration->clear();
    *hasConfiguration = false;
    for (int i = 0; i < arguments.size(); ++i) {
        const auto &argument = arguments.at(i);
        if (argument == "--target" || argument == "-t") {
            if (arguments.value(++i) != "generated_app") return false;
        } else if (argument == "--parallel" || argument == "-j") {
            if (arguments.value(i + 1).toInt() > 0) ++i;
        } else if (argument == "--config") {
            const QString value = arguments.value(++i).trimmed();
            static const QRegularExpression namePattern(QStringLiteral("^[A-Za-z][A-Za-z0-9_-]{0,63}$"));
            if (value.isEmpty() || !namePattern.match(value).hasMatch()) return false;
            if (*hasConfiguration && value.compare(*configuration, Qt::CaseInsensitive) != 0) return false;
            *configuration = value;
            *hasConfiguration = true;
        } else if (argument.startsWith("--config=")) {
            const QString value = argument.mid(9).trimmed();
            static const QRegularExpression namePattern(QStringLiteral("^[A-Za-z][A-Za-z0-9_-]{0,63}$"));
            if (value.isEmpty() || !namePattern.match(value).hasMatch()) return false;
            if (*hasConfiguration && value.compare(*configuration, Qt::CaseInsensitive) != 0) return false;
            *configuration = value;
            *hasConfiguration = true;
        } else if (argument != "--verbose" && argument != "--clean-first") {
            return false;
        }
    }
    return true;
}

struct CacheInspection
{
    enum class Status { Verified, Malformed, WrongSource, WrongProject, CustomLayout };
    Status status = Status::Malformed;
    bool multiConfig = false;
    QString buildType;
    QStringList configurationTypes;
    QString qt6Dir;
    QString cxxCompiler;
};

CacheInspection inspectBuildCache(const QString &source, const QString &build)
{
    CacheInspection result;
    QFile cache(QDir(build).filePath("CMakeCache.txt"));
    if (!QFileInfo(cache).isFile() || cache.size() > 4 * 1024 * 1024 || !cache.open(QIODevice::ReadOnly))
        return result;

    bool foundSource = false;
    bool foundProject = false;
    bool sawConfigTypes = false;
    bool customLayout = false;
    QString generator;
    while (!cache.atEnd()) {
        const auto line = cache.readLine().trimmed();
        if (line.startsWith("CMAKE_HOME_DIRECTORY:INTERNAL=")) {
            const auto home = QString::fromUtf8(line.mid(line.indexOf('=') + 1));
            if (foundSource || QDir::fromNativeSeparators(home).compare(source, pathCase) != 0)
                return result;
            foundSource = true;
        } else if (line.startsWith("CMAKE_PROJECT_NAME:STATIC=")) {
            if (foundProject) return result;
            if (line != "CMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint") {
                result.status = CacheInspection::Status::WrongProject;
                return result;
            }
            foundProject = true;
        } else if (line.startsWith("CMAKE_GENERATOR:")) {
            generator = QString::fromUtf8(line.mid(line.indexOf('=') + 1));
        } else if (line.startsWith("CMAKE_BUILD_TYPE:")) {
            const auto equals = line.indexOf('=');
            if (equals < 0 || !result.buildType.isNull()) return result;
            result.buildType = QString::fromUtf8(line.mid(equals + 1));
        } else if (line.startsWith("CMAKE_CONFIGURATION_TYPES:")) {
            const auto equals = line.indexOf('=');
            const auto value = equals < 0 ? QByteArray{} : line.mid(equals + 1);
            if (sawConfigTypes || value.isEmpty())
                return result;
            sawConfigTypes = true;
            result.configurationTypes = QString::fromUtf8(value).split(';', Qt::SkipEmptyParts);
            if (result.configurationTypes.isEmpty())
                return result;
        } else if (line.startsWith("CMAKE_RUNTIME_OUTPUT_DIRECTORY")
                   || line.startsWith("EXECUTABLE_OUTPUT_PATH:")
                   || line.startsWith("CMAKE_EXECUTABLE_SUFFIX:")
                   || line.startsWith("CMAKE_EXECUTABLE_PREFIX:")) {
            const auto equals = line.indexOf('=');
            if (equals < 0 || equals + 1 == line.size())
                return result;
            customLayout = true;
        } else if (line.startsWith("Qt6_DIR:")) {
            const auto equals = line.indexOf('=');
            const auto value = equals < 0 ? QByteArray{} : line.mid(equals + 1);
            if (!QString::fromUtf8(value).endsWith(QStringLiteral("-NOTFOUND"), Qt::CaseInsensitive))
                result.qt6Dir = QDir::fromNativeSeparators(QString::fromUtf8(value).trimmed());
        } else if (line.startsWith("CMAKE_CXX_COMPILER:")) {
            const auto equals = line.indexOf('=');
            const auto value = equals < 0 ? QByteArray{} : line.mid(equals + 1);
            if (!QString::fromUtf8(value).endsWith(QStringLiteral("-NOTFOUND"), Qt::CaseInsensitive) && result.cxxCompiler.isEmpty())
                result.cxxCompiler = QDir::fromNativeSeparators(QString::fromUtf8(value).trimmed());
        }
    }
    if (!foundSource) {
        result.status = CacheInspection::Status::WrongSource;
        return result;
    }
    if (!foundProject) {
        result.status = CacheInspection::Status::WrongProject;
        return result;
    }
    const bool generatorMultiConfig = BuildEnvironment::isMultiConfigGeneratorName(generator);
    if (generatorMultiConfig && result.configurationTypes.isEmpty()) {
        result.status = CacheInspection::Status::Malformed;
        return result;
    }
    if (customLayout) {
        result.status = CacheInspection::Status::CustomLayout;
        return result;
    }
    result.multiConfig = !result.configurationTypes.isEmpty();
    result.status = CacheInspection::Status::Verified;
    return result;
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

void RuntimeLauncher::setTrustedEnvironment(const BuildEnvironmentSnapshot &snapshot,
                                            const QString &explicitQtPrefix)
{
    m_trustedSnapshot = snapshot;
    m_explicitQtPrefix = explicitQtPrefix.trimmed();
}

void RuntimeLauncher::setUnavailable(BuildIssue issue, const QString &reason)
{
    m_buildIssue = issue;
    m_unavailableReason = reason;
}

void RuntimeLauncher::invalidate()
{
    m_executable.clear();
    m_fingerprint.clear();
    m_digest.clear();
    m_buildIssue = BuildIssue::None;
    m_unavailableReason.clear();
    m_buildDirectory.clear();
    m_configuration.clear();
    m_trustedMinGWCompiler.clear();
    m_qtKit.reset();
    m_environment = {};
    m_hasRuntimeEnvironment = false;
}

namespace {
// As in WorkspaceIo, assume a local single-writer workspace. Check links,
// identity and bytes again after the user confirms and immediately before launch.
QByteArray fingerprint(const QString &path, QByteArray *digest = nullptr)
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
    if (!hash.addData(&file) || file.error() != QFile::NoError || file.pos() != binary.size())
        return {};
    const auto content = hash.result();
    if (digest) *digest = content;
    return (directoryId + '/' + fileId + '/').toUtf8() + content;
}
}

bool RuntimeLauncher::recordBuild(const BuildRequest &request, const BuildResult &result, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    invalidate();
    if (error) error->clear();
    if (isRunning())
        return fail(tr("The generated application is already running."));
    QString configuration;
    bool hasConfiguration = false;
    if (!result.success || !result.configureStarted || result.configureExitCode != 0
        || !result.buildStarted || result.buildExitCode != 0
        || !parseApplicationBuild(request.buildArguments, &configuration, &hasConfiguration))
        return fail(tr("Build the generated application successfully before running it."));

    const auto defaultUnavailable = [] {
        return tr("Could not verify generated_app in the build directory. Rebuild before running.");
    };
    const auto unverified = [this, &fail, &defaultUnavailable](const QString &detail = {}) {
        const QString message = detail.isEmpty() ? defaultUnavailable() : detail;
        setUnavailable(BuildIssue::Unverified, message);
        return fail(message);
    };

    const auto source = checkedDirectory(request.sourceDirectory);
    const auto build = checkedDirectory(request.buildDirectory);
    if (source.isEmpty() || build.isEmpty() || QFileInfo(source).fileName() != "generated-project"
        || source.compare(build, pathCase) == 0 || source.startsWith(build + '/', pathCase)
        || build.startsWith(source + '/', pathCase)
        || !WorkspaceIo::checkPath(source, "CMakeLists.txt", nullptr)
        || !QFileInfo(QDir(source).filePath("CMakeLists.txt")).isFile()
        || !WorkspaceIo::checkPath(build, "CMakeCache.txt", nullptr))
        return unverified();

    const CacheInspection cache = inspectBuildCache(source, build);
    if (cache.status == CacheInspection::Status::WrongSource
        || cache.status == CacheInspection::Status::WrongProject
        || cache.status == CacheInspection::Status::Malformed)
        return unverified();
    if (cache.status == CacheInspection::Status::CustomLayout) {
        setUnavailable(BuildIssue::UnsupportedLayout,
            tr("The editor can only run a single-configuration build with the default output path. Set the generator to Ninja in Advanced settings, choose a new build directory and rebuild."));
        return fail(m_unavailableReason);
    }

    QString binaryDirectory;
    if (cache.multiConfig) {
        if (!hasConfiguration) {
            setUnavailable(BuildIssue::UnsupportedLayout,
                tr("The editor can only run a single-configuration build with the default output path. Set the generator to Ninja in Advanced settings, choose a new build directory and rebuild."));
            return fail(m_unavailableReason);
        }
        if (!cache.configurationTypes.contains(configuration, Qt::CaseSensitive)) {
            return unverified(tr("The build configuration \"%1\" is not listed in CMakeCache.txt (available: %2). Rebuild with a supported configuration.")
                                  .arg(configuration, cache.configurationTypes.join(QStringLiteral(", "))));
        }
        binaryDirectory = checkedDirectory(QDir(build).filePath(configuration));
        if (binaryDirectory.isEmpty()
            || binaryDirectory.compare(QDir(build).filePath(configuration), pathCase) != 0)
            return unverified();
    } else {
        if (hasConfiguration)
            return unverified(tr("The build uses a single-configuration generator, but configuration \"%1\" was requested. Rebuild before running.")
                                  .arg(configuration));
        binaryDirectory = build;
    }

    // Match the cached Qt6_DIR against a configured or detected kit before
    // injecting any development runtime PATH or plugin directory.
    if (!cache.qt6Dir.isEmpty()) {
        QString qtError;
        const auto kit = BuildEnvironment::matchTrustedQtKit(
            cache.qt6Dir, m_trustedSnapshot, m_explicitQtPrefix, &qtError);
        if (!kit)
            return unverified(qtError);
        QStringList trustedMinGWDirs;
        for (const MinGWToolchainInfo &toolchain : m_trustedSnapshot.mingwToolchains) {
            if (toolchain.valid && !toolchain.binDir.isEmpty())
                trustedMinGWDirs.append(toolchain.binDir);
        }
        QString environmentError;
        const QProcessEnvironment environment = BuildEnvironment::buildRuntimeEnvironment(
            *kit, cache.cxxCompiler, QProcessEnvironment::systemEnvironment(), &environmentError,
            trustedMinGWDirs);
        if (environment.isEmpty() || !environmentError.isEmpty())
            return unverified(environmentError);
        m_qtKit = *kit;
        m_environment = environment;
        m_hasRuntimeEnvironment = true;
    }

    const QString path = QDir(binaryDirectory).filePath(executableName);
    const auto bytes = fingerprint(path, &m_digest);
    if (bytes.isEmpty())
        return unverified();
    m_executable = path;
    m_buildDirectory = build;
    m_configuration = hasConfiguration ? configuration : cache.buildType;
    m_fingerprint = bytes;
    if (m_qtKit && m_qtKit->abi == ToolchainAbi::MinGW)
        m_trustedMinGWCompiler = cache.cxxCompiler;
    return true;
}

bool RuntimeLauncher::matchesRecordedBuild() const
{
    return !m_fingerprint.isEmpty() && fingerprint(m_executable) == m_fingerprint;
}

bool RuntimeLauncher::start(QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (error) error->clear();
    if (isRunning())
        return fail(tr("The generated application is already running."));
    if (m_executable.isEmpty())
        return fail(tr("Build the generated application successfully before running it."));
    if (!matchesRecordedBuild()) {
        invalidate();
        return fail(tr("The built application changed. Rebuild before running."));
    }

    m_process = new QProcess(this);
    m_stopping = false;
    m_stdout = QStringDecoder(QStringDecoder::Utf8);
    m_stderr = QStringDecoder(QStringDecoder::Utf8);
    // Strip the environment key as in BuildService. This is not a sandbox:
    // the same Windows user can still read that user's generic credentials.
    const auto environment = m_hasRuntimeEnvironment
        ? m_environment
        : AiCredentialStore::childEnvironment(QProcessEnvironment::systemEnvironment());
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
