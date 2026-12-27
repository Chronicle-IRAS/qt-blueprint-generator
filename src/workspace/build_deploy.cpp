#include "workspace/build_deploy.h"

#include "ai/ai_credential_store.h"
#include "workspace/workspace_file_policy.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <filesystem>

#ifdef Q_OS_WIN
#include "generation/windows_path_p.h"
#endif

namespace {
#ifdef Q_OS_WIN
const QString appBinaryName = QStringLiteral("generated_app.exe");
constexpr auto pathCase = Qt::CaseInsensitive;
#else
const QString appBinaryName = QStringLiteral("generated_app");
constexpr auto pathCase = Qt::CaseSensitive;
#endif

bool fail(QString *error, const QString &message)
{
    if (error)
        *error = message;
    return false;
}

QString normalizedPath(const QString &path)
{
    const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed()));
#ifdef Q_OS_WIN
    if (cleaned.size() > 3 && cleaned.endsWith(QLatin1Char('/')))
        return cleaned.left(cleaned.size() - 1);
#endif
    return cleaned;
}

bool isLinkOrReparse(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymbolicLink())
        return true;
#ifdef Q_OS_WIN
    const QString native = WorkspaceIo::nativeAttributePath(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}

// Reject UNC/device paths, traversal segments, Win32 aliases and links in the
// target or any existing ancestor before any directory or file is touched.
bool safeAbsolute(const QString &rawPath, bool mustExistDir, bool mustExistFile, QString *error)
{
    if (rawPath.trimmed().isEmpty())
        return fail(error, QCoreApplication::translate("BuildDeployService", "Path must not be empty."));
    if (!WorkspaceFilePolicy::validatePathSpelling(rawPath, error))
        return false;
    const QString slashes = QDir::fromNativeSeparators(rawPath);
    if (!QDir::isAbsolutePath(slashes))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Path must be absolute: %1").arg(rawPath));
    if (slashes.split(QLatin1Char('/')).contains(QStringLiteral("..")))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Path must not contain parent-directory traversal: %1").arg(rawPath));
    const QString clean = normalizedPath(slashes);
#ifdef Q_OS_WIN
    if (slashes.trimmed().startsWith(QStringLiteral("//"))
        || clean.startsWith(QStringLiteral("//")) || clean.size() < 3
        || clean.at(0).toUpper() < QLatin1Char('A') || clean.at(0).toUpper() > QLatin1Char('Z')
        || clean.at(1) != QLatin1Char(':') || clean.at(2) != QLatin1Char('/')
        || clean.mid(2).contains(QLatin1Char(':')))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Unsupported Windows path: %1").arg(rawPath));
#endif
    QString cursor = clean;
    while (true) {
        if (isLinkOrReparse(cursor))
            return fail(error, QCoreApplication::translate("BuildDeployService", "Path must not contain symbolic links or reparse points: %1").arg(cursor));
        const QFileInfo info(cursor);
        const QString parent = normalizedPath(info.absolutePath());
        if (parent.isEmpty() || parent == cursor)
            break;
        cursor = parent;
    }
    const QFileInfo target(clean);
    if (mustExistDir && !target.isDir())
        return fail(error, QCoreApplication::translate("BuildDeployService", "Directory does not exist: %1").arg(clean));
    if (mustExistFile && !target.isFile())
        return fail(error, QCoreApplication::translate("BuildDeployService", "File does not exist: %1").arg(clean));
    return true;
}

bool sameNormalizedPath(const QString &left, const QString &right)
{
    const QString a = normalizedPath(left);
    const QString b = normalizedPath(right);
    if (a.isEmpty() || b.isEmpty())
        return false;
    return a.compare(b, pathCase) == 0;
}

QByteArray fileDigest(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file) || file.error() != QFile::NoError)
        return {};
    return hash.result();
}

bool pathsOverlap(const QString &left, const QString &right)
{
    QString a = normalizedPath(left);
    QString b = normalizedPath(right);
    if (a.isEmpty() || b.isEmpty())
        return false;
#ifdef Q_OS_WIN
    a = a.toCaseFolded();
    b = b.toCaseFolded();
#endif
    const QString aPrefix = a.endsWith(QLatin1Char('/')) ? a : a + QLatin1Char('/');
    const QString bPrefix = b.endsWith(QLatin1Char('/')) ? b : b + QLatin1Char('/');
    return a == b || a.startsWith(bPrefix) || b.startsWith(aPrefix);
}

bool overlapsPathOrCanonical(const QString &target, const QString &other)
{
    if (other.trimmed().isEmpty())
        return false;
    if (pathsOverlap(target, other))
        return true;
    const QString canonicalOther = QFileInfo(normalizedPath(other)).canonicalFilePath();
    return !canonicalOther.isEmpty() && pathsOverlap(target, canonicalOther);
}

QString derivedWorkspaceRoot(const DeployRequest &request)
{
    if (!request.workspaceDirectory.trimmed().isEmpty())
        return normalizedPath(request.workspaceDirectory);
    if (request.sourceDirectory.trimmed().isEmpty())
        return {};
    const QFileInfo sourceInfo(normalizedPath(request.sourceDirectory));
    if (sourceInfo.fileName().compare(QStringLiteral("generated-project"), pathCase) != 0)
        return {};
    const QString parent = normalizedPath(sourceInfo.absolutePath());
    if (parent.isEmpty() || QDir(parent).isRoot())
        return {};
    return parent;
}

bool targetConflictsWithBlueprint(const QString &target)
{
    const QDir dir(target);
    if (QFileInfo::exists(dir.filePath(QStringLiteral("blueprint/blueprint.json"))))
        return true;
    QString cursor = target;
    while (true) {
        if (QFileInfo::exists(QDir(cursor).filePath(QStringLiteral("blueprint.json"))))
            return true;
        const QString parent = normalizedPath(QFileInfo(cursor).absolutePath());
        if (parent.isEmpty() || parent == cursor)
            return false;
        cursor = parent;
    }
}

QString pathEnvKey(const QProcessEnvironment &env)
{
    for (const QString &key : env.keys()) {
        if (key.compare(QStringLiteral("PATH"), Qt::CaseInsensitive) == 0)
            return key;
    }
    return QStringLiteral("PATH");
}

QProcessEnvironment environmentWithPathPrefix(const QString &directory, const QProcessEnvironment &base)
{
    QProcessEnvironment env = AiCredentialStore::childEnvironment(base);
    const QString key = pathEnvKey(env);
    QStringList entries;
    QSet<QString> seen;
    const QString cleanDir = normalizedPath(directory);
#ifdef Q_OS_WIN
    const QString dirKey = cleanDir.toCaseFolded();
#else
    const QString dirKey = cleanDir;
#endif
    entries.append(QDir::toNativeSeparators(cleanDir));
    seen.insert(dirKey);
    for (const QString &entry : env.value(key).split(QDir::listSeparator(), Qt::SkipEmptyParts)) {
        const QString cleanEntry = normalizedPath(entry);
#ifdef Q_OS_WIN
        const QString entryKey = cleanEntry.toCaseFolded();
#else
        const QString entryKey = cleanEntry;
#endif
        if (cleanEntry.isEmpty() || seen.contains(entryKey))
            continue;
        seen.insert(entryKey);
        entries.append(entry);
    }
    env.insert(key, entries.join(QDir::listSeparator()));
    return AiCredentialStore::childEnvironment(env);
}

bool verifiedExecutable(const DeployRequest &request, QString *error)
{
    QString err;
    if (!safeAbsolute(request.executablePath, false, true, &err))
        return fail(error, err);
    const QFileInfo binary(request.executablePath);
    const QString cleanBinary = normalizedPath(request.executablePath);
    if (binary.fileName() != appBinaryName || !binary.isExecutable()
        || cleanBinary.compare(binary.canonicalFilePath(), pathCase) != 0)
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not verify the built generated_app executable for deployment."));
    std::error_code ec;
    if (std::filesystem::hard_link_count(binary.filesystemFilePath(), ec) != 1 || ec)
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not verify the built generated_app executable for deployment."));
    QFile file(cleanBinary);
    if (!file.open(QIODevice::ReadOnly))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not read the built generated_app executable for deployment."));
    const QByteArray prefix = file.peek(4);
    if (prefix.size() != 4 || prefix.startsWith("#!"))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not verify the built generated_app executable for deployment."));
#ifdef Q_OS_WIN
    if (!prefix.startsWith("MZ"))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not verify the built generated_app executable for deployment."));
#endif
    const TargetArch binaryArch = BuildEnvironment::detectPeArchitecture(cleanBinary);
    if (binaryArch == TargetArch::Unknown)
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not verify the built generated_app executable for deployment."));
    if (request.qtKit.arch != TargetArch::Unknown && binaryArch != request.qtKit.arch)
        return fail(error, QCoreApplication::translate("BuildDeployService", "The generated application architecture does not match the matched Qt6 kit."));
    if (request.buildDirectory.trimmed().isEmpty()
        || !safeAbsolute(request.buildDirectory, true, false, &err))
        return fail(error, err);
    const QString buildCanonical = QFileInfo(normalizedPath(request.buildDirectory)).canonicalFilePath();
    if (buildCanonical.isEmpty())
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not verify the build directory for deployment."));
    const QString binaryDir = binary.absolutePath();
    if (binaryDir.compare(buildCanonical, pathCase) != 0) {
        const QString relative = normalizedPath(QDir(buildCanonical).relativeFilePath(binaryDir));
        if (relative.isEmpty() || relative == QStringLiteral(".") || relative.contains(QLatin1Char('/'))
            || !WorkspaceFilePolicy::safeRelative(relative))
            return fail(error, QCoreApplication::translate("BuildDeployService", "Could not verify the built generated_app executable for deployment."));
    }
    return true;
}

bool verifiedKit(const DeployRequest &request, QString *error)
{
    const QtKitInfo &kit = request.qtKit;
    if (!kit.valid || kit.rootDir.isEmpty() || kit.qt6Dir.isEmpty() || kit.binDir.isEmpty()) {
        return fail(error, QCoreApplication::translate("BuildDeployService", "The Qt6 kit matched to this build is not valid for deployment."));
    }
    QString err;
    if (!safeAbsolute(kit.rootDir, true, false, &err))
        return fail(error, err);
    if (!safeAbsolute(kit.binDir, true, false, &err))
        return fail(error, err);
    if (!sameNormalizedPath(kit.binDir, kit.rootDir + QStringLiteral("/bin")))
        return fail(error, QCoreApplication::translate("BuildDeployService", "The matched Qt6 kit bin directory is not trusted for deployment."));
    if (kit.windeployqtPath.trimmed().isEmpty())
        return fail(error, QCoreApplication::translate("BuildDeployService", "windeployqt was not found for the matched Qt6 kit. Install the Qt deployment tool or select the matching Qt installation in Advanced settings."));
    if (!safeAbsolute(kit.windeployqtPath, false, true, &err))
        return fail(error, QCoreApplication::translate("BuildDeployService", "windeployqt failed safety validation: %1").arg(err));
    const QFileInfo deployTool(kit.windeployqtPath);
    if (!sameNormalizedPath(deployTool.absolutePath(), kit.binDir)
        || (deployTool.fileName().compare(QStringLiteral("windeployqt.exe"), pathCase) != 0
            && deployTool.fileName().compare(QStringLiteral("windeployqt6.exe"), pathCase) != 0))
        return fail(error, QCoreApplication::translate("BuildDeployService", "The selected windeployqt does not belong to the matched Qt6 kit."));
    std::error_code ec;
    if (std::filesystem::hard_link_count(deployTool.filesystemFilePath(), ec) != 1 || ec)
        return fail(error, QCoreApplication::translate("BuildDeployService", "windeployqt must be a regular PE executable without hard links."));
    if (BuildEnvironment::detectPeArchitecture(normalizedPath(kit.windeployqtPath)) == TargetArch::Unknown)
        return fail(error, QCoreApplication::translate("BuildDeployService", "windeployqt must be a regular PE executable."));
    return true;
}

bool verifiedCache(const DeployRequest &request, QString *error)
{
    const CMakeCacheSummary cache = BuildEnvironment::inspectCMakeCache(request.buildDirectory);
    if (cache.unsafePath || !cache.exists || !cache.readable)
        return fail(error, cache.error.isEmpty()
            ? QCoreApplication::translate("BuildDeployService", "Could not read CMakeCache.txt in the build directory.") : cache.error);
    if (cache.projectName != QStringLiteral("GeneratedBlueprint"))
        return fail(error, QCoreApplication::translate("BuildDeployService", "CMakeCache.txt does not belong to a GeneratedBlueprint project."));
    if (request.sourceDirectory.trimmed().isEmpty() || cache.sourceDirectory.isEmpty())
        return fail(error, QCoreApplication::translate("BuildDeployService", "CMakeCache.txt does not record the generated project source directory."));
    if (!sameNormalizedPath(cache.sourceDirectory, request.sourceDirectory))
        return fail(error, QCoreApplication::translate("BuildDeployService", "CMakeCache.txt belongs to a different generated project."));
    if (cache.qt6Dir.isEmpty())
        return fail(error, QCoreApplication::translate("BuildDeployService", "CMakeCache.txt does not record Qt6_DIR, so the deployment tool cannot be matched to the build."));
    const QString cacheQt = QFileInfo(cache.qt6Dir).canonicalFilePath();
    const QString kitQt = QFileInfo(request.qtKit.qt6Dir).canonicalFilePath();
    if (cacheQt.isEmpty() || kitQt.isEmpty() || cacheQt.compare(kitQt, pathCase) != 0)
        return fail(error, QCoreApplication::translate("BuildDeployService", "CMakeCache.txt Qt6_DIR does not match the selected Qt6 kit."));
    return true;
}

bool verifiedTarget(const DeployRequest &request, QString *error)
{
    QString err;
    if (!safeAbsolute(request.targetDirectory, false, false, &err))
        return fail(error, err);
    const QString target = normalizedPath(request.targetDirectory);
    if (!request.sourceDirectory.trimmed().isEmpty()
        && overlapsPathOrCanonical(target, request.sourceDirectory))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Choose a deployment folder outside the generated source directory."));
    if (!request.workspaceDirectory.trimmed().isEmpty()
        && !safeAbsolute(request.workspaceDirectory, false, false, &err))
        return fail(error, err);
    const QString workspaceRoot = derivedWorkspaceRoot(request);
    if (!workspaceRoot.isEmpty() && overlapsPathOrCanonical(target, workspaceRoot))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Choose a deployment folder outside the workspace directory."));
    if (!request.blueprintDirectory.trimmed().isEmpty()) {
        if (!safeAbsolute(request.blueprintDirectory, false, false, &err))
            return fail(error, err);
        if (overlapsPathOrCanonical(target, request.blueprintDirectory))
            return fail(error, QCoreApplication::translate("BuildDeployService", "Choose a deployment folder outside the blueprint project directory."));
    }
    if (targetConflictsWithBlueprint(target))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Choose a deployment folder outside the blueprint project directory."));
    if (overlapsPathOrCanonical(target, request.buildDirectory)
        || overlapsPathOrCanonical(target, QFileInfo(request.executablePath).absolutePath()))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Choose a deployment folder outside the build directory."));
    const QFileInfo targetInfo(target);
    if (targetInfo.exists()) {
        if (!targetInfo.isDir())
            return fail(error, QCoreApplication::translate("BuildDeployService", "The deployment target must be a directory that is new or empty."));
        if (!QDir(target).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty())
            return fail(error, QCoreApplication::translate("BuildDeployService", "The deployment target directory must be empty or not exist yet. Choose a new folder."));
    }
    const QFileInfo parent(targetInfo.absolutePath());
    if (!targetInfo.exists() && (!parent.isDir()
        || parent.canonicalFilePath().isEmpty()))
        return fail(error, QCoreApplication::translate("BuildDeployService", "The parent of the deployment directory does not exist."));
    return true;
}
}

BuildDeployService::BuildDeployService(QObject *parent) : QObject(parent)
{
    qRegisterMetaType<DeployResult>();
}

BuildDeployService::~BuildDeployService()
{
    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
            m_process->waitForFinished(3000);
        }
        m_process->setParent(nullptr);
        m_process->deleteLater();
        m_process = nullptr;
    }
}

QString BuildDeployService::noticeFileName()
{
    return QStringLiteral("DEPLOY-LICENSE-NOTICE.txt");
}

QString BuildDeployService::defaultLicenseNotice()
{
    return QCoreApplication::translate("BuildDeployService", "This folder contains Qt libraries and plugins deployed by windeployqt.\n"
        "The Blueprint Editor's MIT license does not replace the licenses of Qt or other third-party components.\n"
        "Keep the applicable Qt license texts and third-party notices together with this folder when you share or distribute it.\n"
        "See the Qt installation's LICENSES folder and the Qt license terms that apply to your Qt edition.\n");
}

bool BuildDeployService::validate(const DeployRequest &request, QString *error) const
{
    if (request.targetDirectory.trimmed().isEmpty())
        return fail(error, QCoreApplication::translate("BuildDeployService", "Choose a new or empty deployment directory."));
    if (!verifiedKit(request, error))
        return false;
    if (!verifiedExecutable(request, error))
        return false;
    if (!verifiedCache(request, error))
        return false;
    if (!verifiedTarget(request, error))
        return false;
    return true;
}

bool BuildDeployService::start(const DeployRequest &request, QString *error)
{
    if (error)
        error->clear();
    if (m_running)
        return fail(error, QCoreApplication::translate("BuildDeployService", "A deployment is already running."));
    if (!validate(request, error))
        return false;

    const QString target = normalizedPath(request.targetDirectory);
    const QString sourceExecutable = normalizedPath(request.executablePath);
    const QByteArray expectedDigest = request.expectedDigest;
    if (expectedDigest.size() != 32 || fileDigest(sourceExecutable) != expectedDigest)
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not read the built generated_app executable for deployment."));
    if (!QFileInfo::exists(target) && !QDir().mkpath(target))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not create the deployment directory: %1").arg(target));

    // Re-verify the target, the executable and its bytes immediately before
    // the first write: the directory or executable may have changed after the
    // initial validation.
    QString reverifyError;
    const QFileInfo targetInfo(target);
    const QString canonicalTarget = targetInfo.canonicalFilePath();
    if (!verifiedTarget(request, &reverifyError)
        || !targetInfo.isDir() || isLinkOrReparse(target)
        || canonicalTarget.isEmpty() || canonicalTarget.compare(target, pathCase) != 0
        || !QDir(target).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty()) {
        if (reverifyError.isEmpty())
            reverifyError = QCoreApplication::translate("BuildDeployService", "The deployment target changed before writing. Choose a new folder.");
        return fail(error, reverifyError);
    }
    if (!verifiedKit(request, &reverifyError) || !verifiedCache(request, &reverifyError)
        || !verifiedExecutable(request, &reverifyError))
        return fail(error, reverifyError);
    if (fileDigest(sourceExecutable) != expectedDigest)
        return fail(error, QCoreApplication::translate("BuildDeployService", "The built generated_app executable changed before deployment."));

    const QString deployedBinary = QDir(target).filePath(appBinaryName);
    if (QFileInfo::exists(deployedBinary)
        || !QFile::copy(sourceExecutable, deployedBinary))
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not copy the generated application into the deployment directory."));
    if (isLinkOrReparse(deployedBinary) || fileDigest(deployedBinary) != expectedDigest)
        return fail(error, QCoreApplication::translate("BuildDeployService", "The deployed generated_app executable could not be verified."));

    const QString notice = request.licenseNotice.trimmed().isEmpty()
        ? defaultLicenseNotice() : request.licenseNotice;
    QFile noticeFile(QDir(target).filePath(noticeFileName()));
    const QByteArray noticeBytes = notice.toUtf8();
    if (!noticeFile.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        || noticeFile.write(noticeBytes) != noticeBytes.size() || !noticeFile.flush())
        return fail(error, QCoreApplication::translate("BuildDeployService", "Could not write the license notice into the deployment directory."));
    noticeFile.close();

    m_request = request;
    m_request.targetDirectory = target;
    m_result = {};
    m_result.targetDirectory = target;
    m_stdout = QStringDecoder(QStringDecoder::Utf8);
    m_stderr = QStringDecoder(QStringDecoder::Utf8);
    m_running = true;

    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);
    m_process->setWorkingDirectory(target);
    m_process->setProcessEnvironment(
        environmentWithPathPrefix(request.qtKit.binDir, QProcessEnvironment::systemEnvironment()));
    connect(m_process, &QProcess::readyReadStandardOutput, this, &BuildDeployService::collectOutput);
    connect(m_process, &QProcess::readyReadStandardError, this, &BuildDeployService::collectOutput);
    connect(m_process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) {
                if (!m_running) return;
                QPointer<BuildDeployService> self(this);
                if (!collectOutput() || !self || !m_running)
                    return;
                if (status != QProcess::NormalExit || code != 0) {
                    finish(false, QCoreApplication::translate("BuildDeployService", "windeployqt failed with exit code %1. The folder may contain partial files; choose a new folder and retry.")
                                    .arg(code));
                    return;
                }
                QFile qtConf(QDir(m_request.targetDirectory).filePath(QStringLiteral("qt.conf")));
                const QByteArray config("[Paths]\nPrefix=.\nPlugins=.\n");
                if (!safeAbsolute(m_request.targetDirectory, true, false, nullptr)
                    || isLinkOrReparse(qtConf.fileName())
                    || !qtConf.open(QIODevice::WriteOnly | QIODevice::NewOnly)
                    || qtConf.write(config) != config.size() || !qtConf.flush()) {
                    finish(false, QCoreApplication::translate("BuildDeployService", "windeployqt finished, but qt.conf could not be written. Choose a new folder and retry."));
                    return;
                }
                qtConf.close();
                finish(true);
            });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError reason) {
        if (reason == QProcess::FailedToStart && m_running && m_process) {
            const QString processError = m_process->errorString();
            finish(false, QCoreApplication::translate("BuildDeployService", "Could not start windeployqt: %1").arg(processError));
        }
    });

    QStringList arguments = {QStringLiteral("--no-translations"), QStringLiteral("--dir"), target};
    if (request.buildConfiguration.compare(QStringLiteral("Debug"), Qt::CaseInsensitive) == 0)
        arguments << QStringLiteral("--debug");
    else
        arguments << QStringLiteral("--release");
    arguments << deployedBinary;
    m_process->start(request.qtKit.windeployqtPath, arguments);
    return true;
}

bool BuildDeployService::collectOutput()
{
    if (!m_process) return true;
    const QString output = m_stdout(m_process->readAllStandardOutput());
    const QString diagnostic = m_stderr(m_process->readAllStandardError());
    QPointer<BuildDeployService> self(this);
    if (!output.isEmpty()) {
        m_result.standardOutput += output;
        emit standardOutput(output);
        if (!self) return false;
    }
    if (!diagnostic.isEmpty()) {
        m_result.standardError += diagnostic;
        emit standardError(diagnostic);
        if (!self) return false;
    }
    return true;
}

void BuildDeployService::finish(bool success, const QString &error)
{
    if (!m_running) return;
    QPointer<BuildDeployService> self(this);
    if (!collectOutput() || !self || !m_running) return;
    m_running = false;
    m_result.success = success;
    m_result.error = error;
    m_result.targetDirectory = m_request.targetDirectory;
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    const DeployResult result = m_result;
    emit finished(result);
}
