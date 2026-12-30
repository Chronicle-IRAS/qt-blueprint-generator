#include "workspace/build_environment.h"

#include "ai/ai_credential_store.h"
#include "workspace/build_service.h"
#include "workspace/workspace_file_policy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>
#include <cstdint>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr qint64 MaxCacheFileBytes = 4 * 1024 * 1024;
constexpr qint64 MaxMetadataFileBytes = 1024 * 1024;
constexpr int ProbeTimeoutMs = 5000;

#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity PathCase = Qt::CaseInsensitive;
const QString ExecutableSuffix = QStringLiteral(".exe");
#else
constexpr Qt::CaseSensitivity PathCase = Qt::CaseSensitive;
const QString ExecutableSuffix;
#endif

bool fail(QString *error, const QString &message)
{
    if (error)
        *error = message;
    return false;
}

QString normalizePath(const QString &path)
{
    if (path.isEmpty())
        return {};
    QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed()));
#ifdef Q_OS_WIN
    while (cleaned.size() > 3 && cleaned.endsWith(QLatin1Char('/')))
        cleaned.chop(1);
#else
    while (cleaned.size() > 1 && cleaned.endsWith(QLatin1Char('/')))
        cleaned.chop(1);
#endif
    return cleaned;
}

QString pathKey(const QString &path)
{
    const QString cleaned = normalizePath(path);
#ifdef Q_OS_WIN
    return cleaned.toCaseFolded();
#else
    return cleaned;
#endif
}

bool samePath(const QString &left, const QString &right)
{
    const QString a = normalizePath(left);
    const QString b = normalizePath(right);
    if (a.isEmpty() || b.isEmpty())
        return false;
    return a.compare(b, PathCase) == 0;
}

bool isLinkOrReparsePoint(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymbolicLink())
        return true;
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return true;
#endif
    return false;
}

bool safeAbsolutePath(const QString &rawPath, bool mustExistDir, bool mustExistFile, QString *error)
{
    if (rawPath.trimmed().isEmpty())
        return fail(error, QCoreApplication::translate("BuildEnvironment", "Path must not be empty."));
    if (!WorkspaceFilePolicy::validatePathSpelling(rawPath, error))
        return false;

    const QString slashes = QDir::fromNativeSeparators(rawPath);
    if (!QDir::isAbsolutePath(slashes))
        return fail(error, QCoreApplication::translate("BuildEnvironment", "Path must be absolute: %1").arg(rawPath));
    if (slashes.split(QLatin1Char('/')).contains(QStringLiteral("..")))
        return fail(error, QCoreApplication::translate("BuildEnvironment", "Path must not contain parent-directory traversal segments: %1").arg(rawPath));

    const QString cleaned = normalizePath(slashes);
#ifdef Q_OS_WIN
    if (cleaned.startsWith(QStringLiteral("//"))
        || cleaned.size() < 3
        || !cleaned.at(0).isLetter()
        || cleaned.at(1) != QLatin1Char(':')
        || cleaned.at(2) != QLatin1Char('/')) {
        return fail(error, QCoreApplication::translate("BuildEnvironment", "Unsupported Windows path format: %1").arg(rawPath));
    }
#endif

    QString cursor = cleaned;
    while (true) {
        if (isLinkOrReparsePoint(cursor))
            return fail(error, QCoreApplication::translate("BuildEnvironment", "Path must not contain symbolic links or reparse points: %1").arg(cursor));
        const QFileInfo info(cursor);
        const QString parent = normalizePath(info.absolutePath());
        if (parent.isEmpty() || parent == cursor)
            break;
        cursor = parent;
    }

    const QFileInfo target(cleaned);
    if (mustExistDir && !target.isDir())
        return fail(error, QCoreApplication::translate("BuildEnvironment", "Directory does not exist: %1").arg(cleaned));
    if (mustExistFile && !target.isFile())
        return fail(error, QCoreApplication::translate("BuildEnvironment", "File does not exist: %1").arg(cleaned));
    return true;
}

bool readSafeSmallFile(const QString &path, qint64 maxBytes, QByteArray &out, QString *error)
{
    out.clear();
    if (!safeAbsolutePath(path, false, true, error))
        return false;
    const QFileInfo info(path);
    if (info.size() > maxBytes)
        return fail(error, QCoreApplication::translate("BuildEnvironment", "File exceeds maximum allowed size (%1 bytes): %2").arg(maxBytes).arg(path));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(error, QCoreApplication::translate("BuildEnvironment", "Could not open file for reading: %1").arg(path));
    out = file.read(maxBytes + 1);
    if (out.size() > maxBytes || file.error() != QFile::NoError) {
        out.clear();
        return fail(error, QCoreApplication::translate("BuildEnvironment", "Failed to read file: %1").arg(path));
    }
    return true;
}

QString pathEnvKey(const QProcessEnvironment &env)
{
    for (const QString &key : env.keys()) {
        if (key.compare(QStringLiteral("PATH"), Qt::CaseInsensitive) == 0)
            return key;
    }
    return QStringLiteral("PATH");
}

QStringList splitPathEnv(const QProcessEnvironment &env)
{
    const QString key = pathEnvKey(env);
    const QString value = env.value(key);
    if (value.isEmpty())
        return {};
    return value.split(QDir::listSeparator(), Qt::SkipEmptyParts);
}

void prependToPathEnv(QProcessEnvironment &env, const QStringList &directories)
{
    QStringList sanitized;
    QSet<QString> seen;
    for (const QString &dir : directories) {
        const QString cleaned = normalizePath(dir);
        if (cleaned.isEmpty())
            continue;
        const QString key = pathKey(cleaned);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        sanitized.append(QDir::toNativeSeparators(cleaned));
    }
    if (sanitized.isEmpty())
        return;

    const QString envKey = pathEnvKey(env);
    const QStringList existing = splitPathEnv(env);
    for (const QString &entry : existing) {
        const QString key = pathKey(entry);
        if (!key.isEmpty() && !seen.contains(key)) {
            seen.insert(key);
            sanitized.append(entry);
        }
    }
    env.insert(envKey, sanitized.join(QDir::listSeparator()));
}

QString findExecutableInEnvironment(const QString &nameOrPath, const QProcessEnvironment &env)
{
    const QString trimmed = nameOrPath.trimmed();
    if (trimmed.isEmpty())
        return {};

    if (trimmed.contains(QLatin1Char('/')) || trimmed.contains(QLatin1Char('\\'))) {
        QString error;
        if (safeAbsolutePath(trimmed, false, true, &error))
            return normalizePath(trimmed);
        return {};
    }

    const QStringList searchPaths = splitPathEnv(env);
    if (!searchPaths.isEmpty()) {
        const QString found = QStandardPaths::findExecutable(trimmed, searchPaths);
        if (!found.isEmpty()) {
            QString error;
            if (safeAbsolutePath(found, false, true, &error))
                return normalizePath(found);
        }
    }
    return {};
}

struct SubprocessOutput
{
    bool started = false;
    bool finished = false;
    bool timedOut = false;
    int exitCode = -1;
    QByteArray standardOutput;
    QByteArray standardError;
    QString errorString;
};

SubprocessOutput runProbeProcess(
    const QString &program,
    const QStringList &arguments,
    const QProcessEnvironment &baseEnv,
    int timeoutMs = ProbeTimeoutMs)
{
    SubprocessOutput result;
    QProcess process;
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.setProcessEnvironment(AiCredentialStore::childEnvironment(baseEnv));
    process.start(program, arguments);
    if (!process.waitForStarted(timeoutMs)) {
        result.errorString = process.errorString();
        return result;
    }
    result.started = true;
    if (!process.waitForFinished(timeoutMs)) {
        result.timedOut = true;
        process.kill();
        process.waitForFinished(2000);
        result.errorString = QCoreApplication::translate("BuildEnvironment", "Process timed out while probing: %1").arg(program);
        return result;
    }
    result.finished = (process.exitStatus() == QProcess::NormalExit);
    result.exitCode = process.exitCode();
    result.standardOutput = process.readAllStandardOutput();
    result.standardError = process.readAllStandardError();
    return result;
}

bool isExcludedQtSubdirName(const QString &name)
{
    const QString lower = name.toLower();
    if (lower.isEmpty())
        return true;
    static const QStringList exactExcluded = {
        QStringLiteral("src"),
        QStringLiteral("docs"),
        QStringLiteral("examples"),
        QStringLiteral("tools"),
        QStringLiteral("licenses"),
        QStringLiteral("logs"),
        QStringLiteral("dist"),
        QStringLiteral("installerresources")
    };
    if (exactExcluded.contains(lower))
        return true;
    static const QStringList prefixExcluded = {
        QStringLiteral("android"),
        QStringLiteral("wasm"),
        QStringLiteral("ios"),
        QStringLiteral("winrt"),
        QStringLiteral("uwp"),
        QStringLiteral("tvos"),
        QStringLiteral("visionos"),
        QStringLiteral("macos"),
        QStringLiteral("maintenancetool")
    };
    for (const QString &prefix : prefixExcluded) {
        if (lower.startsWith(prefix))
            return true;
    }
    return false;
}

ToolchainAbi inferAbiFromText(const QString &text)
{
    const QString lower = text.toLower();
    const bool hasMsvc = lower.contains(QStringLiteral("msvc"))
        || lower.contains(QStringLiteral("win32-msvc"))
        || lower.contains(QStringLiteral("visual studio"))
        || lower.endsWith(QStringLiteral("/cl.exe"))
        || lower == QStringLiteral("cl.exe")
        || lower.contains(QStringLiteral("clang-cl"));
    const bool hasMingw = lower.contains(QStringLiteral("mingw"))
        || lower.contains(QStringLiteral("win32-g++"))
        || lower.endsWith(QStringLiteral("/g++.exe"))
        || lower.endsWith(QStringLiteral("/gcc.exe"))
        || lower == QStringLiteral("g++.exe")
        || lower == QStringLiteral("g++");

    if (hasMsvc && !hasMingw)
        return ToolchainAbi::Msvc;
    if (hasMingw && !hasMsvc)
        return ToolchainAbi::MinGW;
    return ToolchainAbi::Unknown;
}

QString matchVsGeneratorForMajor(int majorVersion, const QStringList &supportedGenerators)
{
    if (majorVersion <= 0 || supportedGenerators.isEmpty())
        return {};
    const QString prefix = QStringLiteral("Visual Studio %1 ").arg(majorVersion);
    for (const QString &generator : supportedGenerators) {
        if (generator.startsWith(prefix, Qt::CaseInsensitive))
            return generator;
    }
    const QString exact = QStringLiteral("Visual Studio %1").arg(majorVersion);
    for (const QString &generator : supportedGenerators) {
        if (generator.compare(exact, Qt::CaseInsensitive) == 0)
            return generator;
    }
    return {};
}

QList<TargetArch> detectVsArchitecturesOnDisk(const QString &installationPath)
{
    QList<TargetArch> archs;
    const QString msvcRoot = normalizePath(installationPath + QStringLiteral("/VC/Tools/MSVC"));
    QString err;
    if (!safeAbsolutePath(msvcRoot, true, false, &err))
        return archs;

    const QDir rootDir(msvcRoot);
    const QStringList versions = rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
    auto addUnique = [&archs](TargetArch arch) {
        if (arch != TargetArch::Unknown && !archs.contains(arch))
            archs.append(arch);
    };

    for (const QString &ver : versions) {
        const QString binDir = msvcRoot + QLatin1Char('/') + ver + QStringLiteral("/bin");
        if (!safeAbsolutePath(binDir, true, false, &err))
            continue;

        const QList<QPair<QString, TargetArch>> candidates = {
            {QStringLiteral("Hostx64/x64/cl.exe"), TargetArch::X64},
            {QStringLiteral("Hostx86/x64/cl.exe"), TargetArch::X64},
            {QStringLiteral("Hostx64/x86/cl.exe"), TargetArch::X86},
            {QStringLiteral("Hostx86/x86/cl.exe"), TargetArch::X86},
            {QStringLiteral("Hostx64/arm64/cl.exe"), TargetArch::Arm64},
            {QStringLiteral("Hostarm64/arm64/cl.exe"), TargetArch::Arm64},
        };
        for (const auto &pair : candidates) {
            const QString clPath = binDir + QLatin1Char('/') + pair.first;
            if (safeAbsolutePath(clPath, false, true, &err))
                addUnique(pair.second);
        }
        if (!archs.isEmpty())
            break;
    }
    return archs;
}

void populateVsDiskMetadata(VisualStudioInstallation &installation)
{
    if (installation.installationPath.isEmpty())
        return;
    QString err;
    if (!safeAbsolutePath(installation.installationPath, true, false, &err))
        return;

    const QString vcvars = normalizePath(installation.installationPath + QStringLiteral("/VC/Auxiliary/Build/vcvarsall.bat"));
    if (safeAbsolutePath(vcvars, false, true, &err)) {
        installation.vcvarsallPath = vcvars;
        installation.hasVcTools = true;
        installation.availableArchitectures = detectVsArchitecturesOnDisk(installation.installationPath);
        installation.isValid = true;
    }

    const QString bundledNinja = normalizePath(
        installation.installationPath + QStringLiteral("/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe"));
    if (safeAbsolutePath(bundledNinja, false, true, &err))
        installation.bundledNinjaPath = bundledNinja;
}

QStringList standardQtRoots(const DetectionOptions &options)
{
    QStringList roots;
    QSet<QString> seen;
    auto addRoot = [&roots, &seen](const QString &candidate) {
        const QString cleaned = normalizePath(candidate);
        if (cleaned.isEmpty())
            return;
        const QString key = pathKey(cleaned);
        if (seen.contains(key))
            return;
        QString err;
        if (safeAbsolutePath(cleaned, true, false, &err)) {
            seen.insert(key);
            roots.append(cleaned);
        }
    };

    for (const QString &root : options.additionalQtSearchRoots)
        addRoot(root);

    if (options.scanStandardSystemLocations) {
#ifdef Q_OS_WIN
        const QFileInfoList drives = QDir::drives();
        for (const QFileInfo &drive : drives) {
            const QString drivePath = normalizePath(drive.absoluteFilePath());
            if (!drivePath.isEmpty())
                addRoot(drivePath + QStringLiteral("Qt"));
        }
        const QString userProfile = options.environment.value(QStringLiteral("USERPROFILE"));
        if (!userProfile.isEmpty())
            addRoot(userProfile + QStringLiteral("/Qt"));
#else
        const QString home = options.environment.value(QStringLiteral("HOME"));
        if (!home.isEmpty())
            addRoot(home + QStringLiteral("/Qt"));
        addRoot(QStringLiteral("/opt/Qt"));
#endif
    }
    return roots;
}

QVersionNumber parseVersionFromText(const QString &text)
{
    static const QRegularExpression rx(QStringLiteral(R"((\d+\.\d+(?:\.\d+)?))"));
    const QRegularExpressionMatch match = rx.match(text);
    if (!match.hasMatch())
        return {};
    return QVersionNumber::fromString(match.captured(1));
}

QVersionNumber parseMinGWVersionFromDirName(const QString &path)
{
    // e.g. mingw1310_64 -> 13.1.0, mingw1120_64 -> 11.2.0
    static const QRegularExpression rx(QStringLiteral(R"(mingw(\d{2})(\d)(\d))"), QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = rx.match(path);
    if (match.hasMatch()) {
        return QVersionNumber(
            match.captured(1).toInt(),
            match.captured(2).toInt(),
            match.captured(3).toInt());
    }
    return {};
}

QString extractConfigureOptionValue(const QStringList &args, const QString &shortFlag)
{
    for (int i = 0; i < args.size(); ++i) {
        const QString &arg = args.at(i);
        if (arg == shortFlag) {
            if (i + 1 < args.size())
                return args.at(i + 1);
            return {};
        }
        if (arg.startsWith(shortFlag) && arg.size() > shortFlag.size())
            return arg.mid(shortFlag.size());
    }
    return {};
}

bool hasConfigureOption(const QStringList &args, const QString &shortFlag)
{
    for (int i = 0; i < args.size(); ++i) {
        const QString &arg = args.at(i);
        if (arg == shortFlag || (arg.startsWith(shortFlag) && arg.size() > shortFlag.size()))
            return true;
    }
    return false;
}

QString extractCMakeDefineValue(const QStringList &args, const QString &varName)
{
    // Later command-line definitions replace earlier values. A subsequent
    // unset leaves no explicit value to compare with the cache.
    QString value;
    for (int i = 0; i < args.size(); ++i) {
        QString spec;
        const QString &arg = args.at(i);
        if (arg.startsWith(QStringLiteral("-U"))) {
            const auto pattern = arg.size() == 2 ? args.value(++i) : arg.mid(2);
            if (QRegularExpression::fromWildcard(pattern, Qt::CaseSensitive).match(varName).hasMatch())
                value.clear();
            continue;
        }
        if (arg == QStringLiteral("-D")) {
            if (i + 1 < args.size())
                spec = args.at(++i);
            else
                continue;
        } else if (arg.startsWith(QStringLiteral("-D")) && arg.size() > 2) {
            spec = arg.mid(2);
        } else {
            continue;
        }

        const int eqIndex = spec.indexOf(QLatin1Char('='));
        if (eqIndex <= 0)
            continue;
        QString namePart = spec.left(eqIndex);
        const int colonIndex = namePart.indexOf(QLatin1Char(':'));
        if (colonIndex > 0)
            namePart = namePart.left(colonIndex);
        if (namePart.compare(varName, Qt::CaseSensitive) == 0)
            value = spec.mid(eqIndex + 1);
    }
    return value;
}

bool hasCMakeDefine(const QStringList &args, const QString &varName)
{
    for (int i = 0; i < args.size(); ++i) {
        QString spec;
        const QString &arg = args.at(i);
        if (arg == QStringLiteral("-D")) {
            if (i + 1 < args.size())
                spec = args.at(++i);
            else
                continue;
        } else if (arg.startsWith(QStringLiteral("-D")) && arg.size() > 2) {
            spec = arg.mid(2);
        } else {
            continue;
        }

        const int eqIndex = spec.indexOf(QLatin1Char('='));
        QString namePart = eqIndex > 0 ? spec.left(eqIndex) : spec;
        const int colonIndex = namePart.indexOf(QLatin1Char(':'));
        if (colonIndex > 0)
            namePart = namePart.left(colonIndex);
        if (namePart.compare(varName, Qt::CaseSensitive) == 0)
            return true;
    }
    return false;
}

bool hasBuildOption(const QStringList &args, const QString &longFlag, const QString &shortFlag = {})
{
    for (const QString &arg : args) {
        if (arg == longFlag || arg.startsWith(longFlag + QLatin1Char('=')))
            return true;
        if (!shortFlag.isEmpty() && (arg == shortFlag || arg.startsWith(shortFlag + QLatin1Char('='))))
            return true;
    }
    return false;
}

QString normalizeQt6DirForCompare(const QString &path)
{
    const QString cleaned = normalizePath(path);
    if (cleaned.isEmpty())
        return {};
    if (cleaned.endsWith(QStringLiteral("/lib/cmake/Qt6"), PathCase))
        return cleaned;
    if (cleaned.endsWith(QStringLiteral("/lib/cmake"), PathCase))
        return cleaned + QStringLiteral("/Qt6");
    return cleaned + QStringLiteral("/lib/cmake/Qt6");
}

bool isValidBuildConfigurationName(const QString &config)
{
    if (config.isEmpty() || config.size() > 64)
        return false;
    static const QRegularExpression rx(QStringLiteral("^[A-Za-z][A-Za-z0-9_-]*$"));
    return rx.match(config).hasMatch();
}

CMakeToolInfo probeCMakeExecutable(
    const QString &executablePath,
    const QString &source,
    const QProcessEnvironment &env)
{
    CMakeToolInfo info;
    info.executablePath = normalizePath(executablePath);
    info.source = source;

    QString err;
    if (!safeAbsolutePath(info.executablePath, false, true, &err)) {
        info.error = err;
        return info;
    }

    const SubprocessOutput verOut = runProbeProcess(info.executablePath, {QStringLiteral("--version")}, env);
    if (!verOut.started || !verOut.finished || verOut.exitCode != 0) {
        info.error = verOut.errorString.isEmpty()
            ? QCoreApplication::translate("BuildEnvironment", "Failed to query CMake version from %1.").arg(info.executablePath)
            : verOut.errorString;
        return info;
    }

    const QString versionText = QString::fromUtf8(verOut.standardOutput);
    info.version = BuildEnvironment::parseCMakeVersionOutput(versionText);
    if (info.version.isNull()) {
        info.error = QCoreApplication::translate("BuildEnvironment", "Could not parse CMake version output from %1.").arg(info.executablePath);
        return info;
    }

    info.found = true;
    info.versionString = info.version.toString();
    const QVersionNumber minVersion(BuildEnvironment::MinimumCMakeMajor, BuildEnvironment::MinimumCMakeMinor);
    info.supportedVersion = (info.version >= minVersion);
    if (!info.supportedVersion) {
        info.error = QCoreApplication::translate("BuildEnvironment", "CMake %1 is too old; version %2.%3 or higher is required.")
                         .arg(info.versionString)
                         .arg(BuildEnvironment::MinimumCMakeMajor)
                         .arg(BuildEnvironment::MinimumCMakeMinor);
    }

    const SubprocessOutput helpOut = runProbeProcess(info.executablePath, {QStringLiteral("--help")}, env);
    if (helpOut.started && helpOut.finished && helpOut.exitCode == 0) {
        info.supportedGenerators = BuildEnvironment::parseCMakeHelpGenerators(
            QString::fromUtf8(helpOut.standardOutput));
    }

    return info;
}

CMakeToolInfo detectCMake(const DetectionOptions &options, const QStringList &qtRoots)
{
    const QString explicitCMake = options.explicitSettings.cmakeExecutable.trimmed();
    if (!explicitCMake.isEmpty()) {
        QString resolved = explicitCMake;
        if (!QDir::isAbsolutePath(QDir::fromNativeSeparators(explicitCMake))) {
            resolved = findExecutableInEnvironment(explicitCMake, options.environment);
            if (resolved.isEmpty()) {
                CMakeToolInfo missing;
                missing.executablePath = explicitCMake;
                missing.source = QStringLiteral("explicit");
                missing.error = QCoreApplication::translate("BuildEnvironment", "Configured CMake executable was not found: %1").arg(explicitCMake);
                return missing;
            }
        }
        return probeCMakeExecutable(resolved, QStringLiteral("explicit"), options.environment);
    }

    QList<QPair<QString, QString>> candidates;
    QSet<QString> seen;
    auto addCandidate = [&candidates, &seen](const QString &path, const QString &source) {
        const QString cleaned = normalizePath(path);
        if (cleaned.isEmpty())
            return;
        const QString key = pathKey(cleaned);
        if (seen.contains(key))
            return;
        seen.insert(key);
        candidates.append({cleaned, source});
    };

    const QString fromPath = findExecutableInEnvironment(QStringLiteral("cmake"), options.environment);
    if (!fromPath.isEmpty())
        addCandidate(fromPath, QStringLiteral("PATH"));

    for (const QString &extra : options.additionalCMakeSearchPaths) {
        const QFileInfo fi(extra);
        if (fi.isDir())
            addCandidate(extra + QStringLiteral("/cmake") + ExecutableSuffix, QStringLiteral("standard"));
        else
            addCandidate(extra, QStringLiteral("standard"));
    }

    if (options.scanStandardSystemLocations) {
#ifdef Q_OS_WIN
        const QString pf = options.environment.value(QStringLiteral("ProgramFiles"));
        const QString pf86 = options.environment.value(QStringLiteral("ProgramFiles(x86)"));
        if (!pf.isEmpty())
            addCandidate(pf + QStringLiteral("/CMake/bin/cmake.exe"), QStringLiteral("standard"));
        if (!pf86.isEmpty())
            addCandidate(pf86 + QStringLiteral("/CMake/bin/cmake.exe"), QStringLiteral("standard"));
        addCandidate(QStringLiteral("C:/Program Files/CMake/bin/cmake.exe"), QStringLiteral("standard"));
#else
        addCandidate(QStringLiteral("/usr/bin/cmake"), QStringLiteral("standard"));
        addCandidate(QStringLiteral("/usr/local/bin/cmake"), QStringLiteral("standard"));
#endif
    }

    for (const QString &qtRoot : qtRoots) {
        addCandidate(qtRoot + QStringLiteral("/Tools/CMake_64/bin/cmake") + ExecutableSuffix,
                     QStringLiteral("qt-tools"));
        addCandidate(qtRoot + QStringLiteral("/Tools/CMake/bin/cmake") + ExecutableSuffix,
                     QStringLiteral("qt-tools"));
    }

    CMakeToolInfo bestUnsupported;
    for (const auto &pair : candidates) {
        CMakeToolInfo probed = probeCMakeExecutable(pair.first, pair.second, options.environment);
        if (probed.found && probed.supportedVersion)
            return probed;
        if (probed.found && !bestUnsupported.found)
            bestUnsupported = probed;
    }

    if (bestUnsupported.found)
        return bestUnsupported;

    CMakeToolInfo notFound;
    notFound.error = QCoreApplication::translate("BuildEnvironment", "CMake was not found on PATH or in standard installation directories.");
    return notFound;
}

QList<VisualStudioInstallation> detectVisualStudios(
    const DetectionOptions &options,
    const QStringList &supportedGenerators,
    QStringList &diagnostics)
{
    QList<VisualStudioInstallation> results;
    QSet<QString> seenPaths;

    auto addInstallation = [&results, &seenPaths](VisualStudioInstallation inst) {
        if (inst.installationPath.isEmpty())
            return;
        const QString key = pathKey(inst.installationPath);
        if (seenPaths.contains(key))
            return;
        if (!inst.isValid)
            return;
        seenPaths.insert(key);
        results.append(std::move(inst));
    };

    const QString explicitVs = options.explicitSettings.vsInstallationPath.trimmed();
    if (!explicitVs.isEmpty()) {
        QString err;
        if (safeAbsolutePath(explicitVs, true, false, &err)) {
            VisualStudioInstallation inst;
            inst.installationPath = normalizePath(explicitVs);
            inst.displayName = QFileInfo(inst.installationPath).fileName();
            if (inst.installationPath.contains(QStringLiteral("2026")))
                inst.majorVersion = 18;
            else if (inst.installationPath.contains(QStringLiteral("2022")))
                inst.majorVersion = 17;
            else if (inst.installationPath.contains(QStringLiteral("2019")))
                inst.majorVersion = 16;
            else if (inst.installationPath.contains(QStringLiteral("2017")))
                inst.majorVersion = 15;
            inst.matchedCMakeGenerator = matchVsGeneratorForMajor(inst.majorVersion, supportedGenerators);
            populateVsDiskMetadata(inst);
            addInstallation(inst);
        } else {
            diagnostics.append(QCoreApplication::translate("BuildEnvironment", "Explicit Visual Studio path is invalid: %1").arg(err));
        }
    }

    QString vswherePath = options.vswhereExecutable.trimmed();
    if (vswherePath.isEmpty() && options.scanStandardSystemLocations) {
#ifdef Q_OS_WIN
        const QString pf86 = options.environment.value(
            QStringLiteral("ProgramFiles(x86)"), QStringLiteral("C:/Program Files (x86)"));
        const QString candidate = normalizePath(
            pf86 + QStringLiteral("/Microsoft Visual Studio/Installer/vswhere.exe"));
        QString err;
        if (safeAbsolutePath(candidate, false, true, &err))
            vswherePath = candidate;
#endif
    }

    if (!vswherePath.isEmpty()) {
        QString err;
        if (safeAbsolutePath(vswherePath, false, true, &err)) {
            const QStringList primaryArgs = {
                QStringLiteral("-all"),
                QStringLiteral("-products"), QStringLiteral("*"),
                QStringLiteral("-requires"), QStringLiteral("Microsoft.VisualStudio.Component.VC.Tools.x86.x64"),
                QStringLiteral("-utf8"),
                QStringLiteral("-format"), QStringLiteral("json")
            };
            SubprocessOutput out = runProbeProcess(vswherePath, primaryArgs, options.environment);
            QList<VisualStudioInstallation> parsed;
            if (out.started && out.finished && out.exitCode == 0)
                parsed = BuildEnvironment::parseVsWhereJson(out.standardOutput, supportedGenerators);

            bool anyValid = false;
            for (const auto &inst : parsed) {
                if (inst.isValid) {
                    anyValid = true;
                    break;
                }
            }

            if (!anyValid) {
                const QStringList fallbackArgs = {
                    QStringLiteral("-all"),
                    QStringLiteral("-products"), QStringLiteral("*"),
                    QStringLiteral("-utf8"),
                    QStringLiteral("-format"), QStringLiteral("json")
                };
                SubprocessOutput fallbackOut = runProbeProcess(vswherePath, fallbackArgs, options.environment);
                if (fallbackOut.started && fallbackOut.finished && fallbackOut.exitCode == 0)
                    parsed = BuildEnvironment::parseVsWhereJson(fallbackOut.standardOutput, supportedGenerators);
            }

            for (const auto &inst : parsed)
                addInstallation(inst);
        }
    }

    std::sort(results.begin(), results.end(), [](const VisualStudioInstallation &a, const VisualStudioInstallation &b) {
        if (a.majorVersion != b.majorVersion)
            return a.majorVersion > b.majorVersion;
        return a.installationVersion > b.installationVersion;
    });
    return results;
}

QList<QtKitInfo> detectQtKits(
    const DetectionOptions &options,
    const QStringList &qtRoots,
    QStringList &diagnostics)
{
    QList<QtKitInfo> kits;
    QSet<QString> seenRoots;

    auto tryAddKit = [&kits, &seenRoots](const QString &candidate, const QString &source, QString *outError = nullptr) {
        QString err;
        QtKitInfo info = BuildEnvironment::inspectQtKit(candidate, &err);
        if (!info.valid) {
            if (outError)
                *outError = err;
            return;
        }
        const QString key = pathKey(info.rootDir);
        if (seenRoots.contains(key))
            return;
        seenRoots.insert(key);
        info.source = source;
        kits.append(std::move(info));
    };

    const QString explicitQt = options.explicitSettings.qtPrefixPath.trimmed();
    if (!explicitQt.isEmpty()) {
        QString err;
        tryAddKit(explicitQt, QStringLiteral("explicit"), &err);
        if (!err.isEmpty())
            diagnostics.append(QCoreApplication::translate("BuildEnvironment", "Configured Qt6 path is invalid: %1").arg(err));
    }

    const QString envQt6Dir = options.environment.value(QStringLiteral("Qt6_DIR")).trimmed();
    if (!envQt6Dir.isEmpty())
        tryAddKit(envQt6Dir, QStringLiteral("environment"));

    const QString envPrefix = options.environment.value(QStringLiteral("CMAKE_PREFIX_PATH")).trimmed();
    if (!envPrefix.isEmpty()) {
        const QStringList entries = envPrefix.split(QDir::listSeparator(), Qt::SkipEmptyParts);
        for (const QString &entry : entries)
            tryAddKit(entry.trimmed(), QStringLiteral("environment"));
    }

    for (const QString &qtRoot : qtRoots) {
        const QDir rootDir(qtRoot);
        const QStringList versionDirs = rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
        for (const QString &verEntry : versionDirs) {
            if (!verEntry.startsWith(QStringLiteral("6.")))
                continue;
            const QString verPath = normalizePath(rootDir.filePath(verEntry));
            QString err;
            if (!safeAbsolutePath(verPath, true, false, &err))
                continue;
            const QDir verDir(verPath);
            const QStringList kitEntries = verDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QString &kitEntry : kitEntries) {
                if (isExcludedQtSubdirName(kitEntry))
                    continue;
                tryAddKit(verDir.filePath(kitEntry), QStringLiteral("detected"));
            }
        }
    }

    std::sort(kits.begin(), kits.end(), [](const QtKitInfo &a, const QtKitInfo &b) {
        auto sourceRank = [](const QString &src) {
            if (src == QStringLiteral("explicit")) return 3;
            if (src == QStringLiteral("environment")) return 2;
            return 1;
        };
        if (sourceRank(a.source) != sourceRank(b.source))
            return sourceRank(a.source) > sourceRank(b.source);
        if (a.windeployqtPath.isEmpty() != b.windeployqtPath.isEmpty())
            return !a.windeployqtPath.isEmpty();
        if (a.version != b.version)
            return a.version > b.version;
        return a.rootDir < b.rootDir;
    });
    return kits;
}

MinGWToolchainInfo inspectMinGWBinDir(
    const QString &binDirRaw,
    bool fromQtTools,
    const QString &source,
    const QProcessEnvironment &env)
{
    MinGWToolchainInfo info;
    QString err;
    if (!safeAbsolutePath(binDirRaw, true, false, &err))
        return info;
    const QString binDir = normalizePath(binDirRaw);
    const QString gxx = normalizePath(binDir + QStringLiteral("/g++") + ExecutableSuffix);
    if (!safeAbsolutePath(gxx, false, true, &err))
        return info;

    info.valid = true;
    info.binDir = binDir;
    info.gxxPath = gxx;
    info.fromQtTools = fromQtTools;
    info.source = source;

    const QString gcc = normalizePath(binDir + QStringLiteral("/gcc") + ExecutableSuffix);
    if (safeAbsolutePath(gcc, false, true, &err))
        info.gccPath = gcc;

    const QString make = normalizePath(binDir + QStringLiteral("/mingw32-make") + ExecutableSuffix);
    if (safeAbsolutePath(make, false, true, &err))
        info.makePath = make;

    info.arch = BuildEnvironment::detectPeArchitecture(gxx);
    if (info.arch == TargetArch::Unknown)
        info.arch = BuildEnvironment::archFromPlatformOrName(binDir);

    info.version = parseMinGWVersionFromDirName(binDir);
    if (info.version.isNull()) {
        const SubprocessOutput out = runProbeProcess(gxx, {QStringLiteral("-dumpversion")}, env, 3000);
        if (out.started && out.finished && out.exitCode == 0)
            info.version = parseVersionFromText(QString::fromUtf8(out.standardOutput).trimmed());
    }
    if (!info.version.isNull())
        info.versionString = info.version.toString();

    const QString archLabel = BuildEnvironment::archDisplayName(info.arch);
    info.displayName = info.versionString.isEmpty()
        ? QStringLiteral("MinGW (%1)").arg(archLabel)
        : QStringLiteral("MinGW %1 (%2)").arg(info.versionString, archLabel);
    if (fromQtTools)
        info.displayName += QStringLiteral(" [Qt Tools]");
    return info;
}

QList<MinGWToolchainInfo> detectMinGWToolchains(
    const DetectionOptions &options,
    const QStringList &qtRoots)
{
    QList<MinGWToolchainInfo> toolchains;
    QSet<QString> seenBinDirs;

    auto tryAdd = [&toolchains, &seenBinDirs, &options](const QString &binDir, bool fromQtTools, const QString &source) {
        const QString cleaned = normalizePath(binDir);
        if (cleaned.isEmpty())
            return;
        const QString key = pathKey(cleaned);
        if (seenBinDirs.contains(key))
            return;
        MinGWToolchainInfo info = inspectMinGWBinDir(cleaned, fromQtTools, source, options.environment);
        if (info.valid) {
            seenBinDirs.insert(key);
            toolchains.append(std::move(info));
        }
    };

    const QString explicitMinGW = options.explicitSettings.mingwBinDir.trimmed();
    if (!explicitMinGW.isEmpty())
        tryAdd(explicitMinGW, false, QStringLiteral("explicit"));

    // Qt Tools MinGW takes priority over generic PATH MinGW (e.g. TDM-GCC)
    for (const QString &qtRoot : qtRoots) {
        const QString toolsPath = normalizePath(qtRoot + QStringLiteral("/Tools"));
        QString err;
        if (!safeAbsolutePath(toolsPath, true, false, &err))
            continue;
        const QDir toolsDir(toolsPath);
        const QStringList entries = toolsDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
        for (const QString &entry : entries) {
            if (entry.toLower().startsWith(QStringLiteral("mingw")))
                tryAdd(toolsDir.filePath(entry + QStringLiteral("/bin")), true, QStringLiteral("qt-tools"));
        }
    }

    for (const QString &extra : options.additionalMinGWSearchPaths) {
        const QString cleaned = normalizePath(extra);
        if (QFileInfo(cleaned + QStringLiteral("/g++") + ExecutableSuffix).isFile())
            tryAdd(cleaned, cleaned.toLower().contains(QStringLiteral("/tools/mingw")), QStringLiteral("detected"));
        else if (QFileInfo(cleaned + QStringLiteral("/bin/g++") + ExecutableSuffix).isFile())
            tryAdd(cleaned + QStringLiteral("/bin"), cleaned.toLower().contains(QStringLiteral("/tools/mingw")), QStringLiteral("detected"));
    }

    const QStringList pathDirs = splitPathEnv(options.environment);
    for (const QString &dir : pathDirs) {
        const QString cleaned = normalizePath(dir);
        if (cleaned.isEmpty())
            continue;
        const QString gxx = cleaned + QStringLiteral("/g++") + ExecutableSuffix;
        const QString make = cleaned + QStringLiteral("/mingw32-make") + ExecutableSuffix;
        if (QFileInfo(gxx).isFile()
            && (QFileInfo(make).isFile() || cleaned.toLower().contains(QStringLiteral("mingw")))) {
            tryAdd(cleaned, cleaned.toLower().contains(QStringLiteral("/tools/mingw")), QStringLiteral("PATH"));
        }
    }

    std::sort(toolchains.begin(), toolchains.end(), [](const MinGWToolchainInfo &a, const MinGWToolchainInfo &b) {
        auto rank = [](const MinGWToolchainInfo &t) {
            if (t.source == QStringLiteral("explicit")) return 3;
            if (t.fromQtTools) return 2;
            return 1;
        };
        if (rank(a) != rank(b))
            return rank(a) > rank(b);
        if (a.version != b.version)
            return a.version > b.version;
        return a.binDir < b.binDir;
    });
    return toolchains;
}

NinjaToolInfo probeNinjaExecutable(
    const QString &path,
    const QString &source,
    const QProcessEnvironment &env)
{
    NinjaToolInfo info;
    info.executablePath = normalizePath(path);
    info.source = source;
    QString err;
    if (!safeAbsolutePath(info.executablePath, false, true, &err)) {
        info.error = err;
        return info;
    }
    info.found = true;
    const SubprocessOutput out = runProbeProcess(info.executablePath, {QStringLiteral("--version")}, env, 3000);
    if (out.started && out.finished && out.exitCode == 0)
        info.versionString = QString::fromUtf8(out.standardOutput).trimmed();
    return info;
}

NinjaToolInfo detectNinja(
    const DetectionOptions &options,
    const QStringList &qtRoots,
    const QList<VisualStudioInstallation> &visualStudios)
{
    const QString explicitNinja = options.explicitSettings.ninjaExecutable.trimmed();
    if (!explicitNinja.isEmpty()) {
        QString resolved = explicitNinja;
        if (!QDir::isAbsolutePath(QDir::fromNativeSeparators(explicitNinja))) {
            resolved = findExecutableInEnvironment(explicitNinja, options.environment);
            if (resolved.isEmpty()) {
                NinjaToolInfo missing;
                missing.executablePath = explicitNinja;
                missing.source = QStringLiteral("explicit");
                missing.error = QCoreApplication::translate("BuildEnvironment", "Configured Ninja executable was not found: %1").arg(explicitNinja);
                return missing;
            }
        }
        return probeNinjaExecutable(resolved, QStringLiteral("explicit"), options.environment);
    }

    const QString fromPath = findExecutableInEnvironment(QStringLiteral("ninja"), options.environment);
    if (!fromPath.isEmpty())
        return probeNinjaExecutable(fromPath, QStringLiteral("PATH"), options.environment);

    for (const QString &extra : options.additionalNinjaSearchPaths) {
        const QFileInfo fi(extra);
        const QString candidate = fi.isDir()
            ? normalizePath(extra + QStringLiteral("/ninja") + ExecutableSuffix)
            : normalizePath(extra);
        QString err;
        if (safeAbsolutePath(candidate, false, true, &err))
            return probeNinjaExecutable(candidate, QStringLiteral("detected"), options.environment);
    }

    for (const QString &qtRoot : qtRoots) {
        const QString candidate = normalizePath(qtRoot + QStringLiteral("/Tools/Ninja/ninja") + ExecutableSuffix);
        QString err;
        if (safeAbsolutePath(candidate, false, true, &err))
            return probeNinjaExecutable(candidate, QStringLiteral("qt-tools"), options.environment);
    }

    for (const VisualStudioInstallation &vs : visualStudios) {
        if (!vs.bundledNinjaPath.isEmpty())
            return probeNinjaExecutable(vs.bundledNinjaPath, QStringLiteral("vs-bundled"), options.environment);
    }

    NinjaToolInfo notFound;
    notFound.error = QCoreApplication::translate("BuildEnvironment", "Ninja was not found.");
    return notFound;
}

bool cmakeSupportsGenerator(const CMakeToolInfo &cmake, const QString &generatorName)
{
    if (generatorName.isEmpty())
        return false;
    for (const QString &supported : cmake.supportedGenerators) {
        if (supported.compare(generatorName, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

int presetTierScore(const ToolchainPreset &preset, bool fromQtToolsMinGW)
{
    if (preset.abi == ToolchainAbi::Msvc && preset.generatorKind == GeneratorKind::VisualStudio)
        return 5;
    if (preset.abi == ToolchainAbi::Msvc && preset.generatorKind == GeneratorKind::Ninja)
        return 4;
    if (preset.abi == ToolchainAbi::MinGW && preset.generatorKind == GeneratorKind::Ninja)
        return fromQtToolsMinGW ? 3 : 1;
    if (preset.abi == ToolchainAbi::MinGW && preset.generatorKind == GeneratorKind::MinGWMakefiles)
        return fromQtToolsMinGW ? 2 : 0;
    return -1;
}

int archPreferenceScore(TargetArch arch)
{
    switch (arch) {
    case TargetArch::X64: return 3;
    case TargetArch::Arm64: return 2;
    case TargetArch::X86: return 1;
    case TargetArch::Unknown: break;
    }
    return 0;
}

QString sanitizeSuffixHint(const QString &hint)
{
    QString out;
    bool prevDash = false;
    for (QChar ch : hint.toLower()) {
        if (ch.isLetterOrNumber() && ch.unicode() < 128) {
            out.append(ch);
            prevDash = false;
        } else if (!prevDash && !out.isEmpty()) {
            out.append(QLatin1Char('-'));
            prevDash = true;
        }
    }
    while (out.endsWith(QLatin1Char('-')))
        out.chop(1);
    if (out.isEmpty())
        out = QStringLiteral("clean");
    if (out.size() > 32)
        out.truncate(32);
    return out;
}

const QString KeyCMakeExecutable = QStringLiteral("buildEnvironment/cmakeExecutable");
const QString KeyGenerator = QStringLiteral("buildEnvironment/generator");
const QString KeyGeneratorPlatform = QStringLiteral("buildEnvironment/generatorPlatform");
const QString KeyBuildConfiguration = QStringLiteral("buildEnvironment/buildConfiguration");
const QString KeyQtPrefixPath = QStringLiteral("buildEnvironment/qtPrefixPath");
const QString KeyNinjaExecutable = QStringLiteral("buildEnvironment/ninjaExecutable");
const QString KeyWindeployqtExecutable = QStringLiteral("buildEnvironment/windeployqtExecutable");
const QString KeyMinGWBinDir = QStringLiteral("buildEnvironment/mingwBinDir");
const QString KeyVsInstallationPath = QStringLiteral("buildEnvironment/vsInstallationPath");
const QString KeySelectedPresetId = QStringLiteral("buildEnvironment/selectedPresetId");
const QString KeyExtraConfigureArgs = QStringLiteral("buildEnvironment/extraConfigureArguments");
const QString KeyExtraBuildArgs = QStringLiteral("buildEnvironment/extraBuildArguments");

} // namespace

bool CMakeCacheSummary::isMultiConfig() const
{
    return !configurationTypes.isEmpty() || BuildEnvironment::isMultiConfigGeneratorName(generator);
}

namespace BuildEnvironment {

QString abiDisplayName(ToolchainAbi abi)
{
    switch (abi) {
    case ToolchainAbi::Msvc: return QStringLiteral("MSVC");
    case ToolchainAbi::MinGW: return QStringLiteral("MinGW");
    case ToolchainAbi::Unknown: break;
    }
    return QCoreApplication::translate("BuildEnvironment", "Unknown");
}

QString archDisplayName(TargetArch arch)
{
    switch (arch) {
    case TargetArch::X64: return QStringLiteral("x64");
    case TargetArch::X86: return QStringLiteral("x86");
    case TargetArch::Arm64: return QStringLiteral("ARM64");
    case TargetArch::Unknown: break;
    }
    return QCoreApplication::translate("BuildEnvironment", "Unknown");
}

QString cmakePlatformForArch(TargetArch arch)
{
    switch (arch) {
    case TargetArch::X64: return QStringLiteral("x64");
    case TargetArch::X86: return QStringLiteral("Win32");
    case TargetArch::Arm64: return QStringLiteral("ARM64");
    case TargetArch::Unknown: break;
    }
    return {};
}

QString vcvarsArchArgument(TargetArch arch)
{
    switch (arch) {
    case TargetArch::X64: return QStringLiteral("x64");
    case TargetArch::X86: return QStringLiteral("x86");
    case TargetArch::Arm64: return QStringLiteral("arm64");
    case TargetArch::Unknown: break;
    }
    return {};
}

TargetArch archFromPlatformOrName(const QString &text)
{
    const QString lower = text.trimmed().toLower();
    if (lower.isEmpty())
        return TargetArch::Unknown;

    if (lower == QStringLiteral("arm64") || lower == QStringLiteral("aarch64")
        || lower.contains(QStringLiteral("arm64")) || lower.contains(QStringLiteral("aarch64"))) {
        return TargetArch::Arm64;
    }
    if (lower == QStringLiteral("x64") || lower == QStringLiteral("amd64")
        || lower == QStringLiteral("x86_64") || lower == QStringLiteral("win64")
        || lower.contains(QStringLiteral("x86_64")) || lower.contains(QStringLiteral("amd64"))
        || lower.contains(QStringLiteral("/x64/")) || lower.endsWith(QStringLiteral("_64"))
        || lower.contains(QStringLiteral("_64/"))) {
        return TargetArch::X64;
    }
    if (lower == QStringLiteral("win32") || lower == QStringLiteral("x86")
        || lower == QStringLiteral("i386") || lower == QStringLiteral("i686")
        || lower.contains(QStringLiteral("win32")) || lower.contains(QStringLiteral("/x86/"))
        || lower.contains(QStringLiteral("i386")) || lower.contains(QStringLiteral("i686"))
        || lower.endsWith(QStringLiteral("_32")) || lower.contains(QStringLiteral("_32/"))) {
        return TargetArch::X86;
    }
    return TargetArch::Unknown;
}

GeneratorKind generatorKindFromName(const QString &generatorName)
{
    const QString trimmed = generatorName.trimmed();
    if (trimmed.isEmpty())
        return GeneratorKind::Unknown;
    if (trimmed.startsWith(QStringLiteral("Visual Studio"), Qt::CaseInsensitive))
        return GeneratorKind::VisualStudio;
    if (trimmed.compare(QStringLiteral("Ninja"), Qt::CaseInsensitive) == 0
        || trimmed.compare(QStringLiteral("Ninja Multi-Config"), Qt::CaseInsensitive) == 0) {
        return GeneratorKind::Ninja;
    }
    if (trimmed.compare(QStringLiteral("MinGW Makefiles"), Qt::CaseInsensitive) == 0)
        return GeneratorKind::MinGWMakefiles;
    return GeneratorKind::Unknown;
}

bool isMultiConfigGeneratorName(const QString &generatorName)
{
    const QString trimmed = generatorName.trimmed();
    if (trimmed.isEmpty())
        return false;
    return trimmed.startsWith(QStringLiteral("Visual Studio"), Qt::CaseInsensitive)
        || trimmed.compare(QStringLiteral("Ninja Multi-Config"), Qt::CaseInsensitive) == 0
        || trimmed.compare(QStringLiteral("Xcode"), Qt::CaseInsensitive) == 0;
}

QString failureCategoryName(BuildFailureCategory category)
{
    switch (category) {
    case BuildFailureCategory::None: return QStringLiteral("None");
    case BuildFailureCategory::MissingCMake: return QStringLiteral("MissingCMake");
    case BuildFailureCategory::UnsupportedCMakeVersion: return QStringLiteral("UnsupportedCMakeVersion");
    case BuildFailureCategory::CacheConflict: return QStringLiteral("CacheConflict");
    case BuildFailureCategory::AbiMismatch: return QStringLiteral("AbiMismatch");
    case BuildFailureCategory::MissingGenerator: return QStringLiteral("MissingGenerator");
    case BuildFailureCategory::MissingBuildTool: return QStringLiteral("MissingBuildTool");
    case BuildFailureCategory::MissingQt6: return QStringLiteral("MissingQt6");
    case BuildFailureCategory::MissingCompiler: return QStringLiteral("MissingCompiler");
    case BuildFailureCategory::MissingVcvars: return QStringLiteral("MissingVcvars");
    case BuildFailureCategory::InvalidBuildConfiguration: return QStringLiteral("InvalidBuildConfiguration");
    case BuildFailureCategory::UnsupportedMultiConfigLayout: return QStringLiteral("UnsupportedMultiConfigLayout");
    case BuildFailureCategory::MissingWindeployqt: return QStringLiteral("MissingWindeployqt");
    case BuildFailureCategory::DeployTargetNotEmpty: return QStringLiteral("DeployTargetNotEmpty");
    case BuildFailureCategory::RuntimeMissingDll: return QStringLiteral("RuntimeMissingDll");
    case BuildFailureCategory::CompileOrLinkError: return QStringLiteral("CompileOrLinkError");
    case BuildFailureCategory::Unknown: break;
    }
    return QStringLiteral("Unknown");
}

QVersionNumber parseCMakeVersionOutput(const QString &output)
{
    static const QRegularExpression rx(
        QStringLiteral(R"(cmake\S*\s+version\s+(\d+(?:\.\d+)+))"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = rx.match(output);
    if (!match.hasMatch())
        return {};
    return QVersionNumber::fromString(match.captured(1));
}

QStringList parseCMakeHelpGenerators(const QString &output)
{
    QStringList generators;
    QSet<QString> seen;

    auto addGenerator = [&generators, &seen](QString name) {
        name = name.trimmed();
        if (name.startsWith(QLatin1Char('*')))
            name = name.mid(1).trimmed();
        static const QRegularExpression archSuffix(QStringLiteral(R"(\s*\[arch\]\s*$)"),
                                                   QRegularExpression::CaseInsensitiveOption);
        name.remove(archSuffix);
        name = name.trimmed();
        if (name.isEmpty() || name.startsWith(QLatin1Char('-')))
            return;
        const QString key = name.toLower();
        if (!seen.contains(key)) {
            seen.insert(key);
            generators.append(name);
        }
    };

    const QStringList lines = output.split(QLatin1Char('\n'));
    bool inGeneratorsSection = false;
    QString pendingName;

    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const QString trimmed = line.trimmed();

        if (!inGeneratorsSection) {
            if (trimmed == QStringLiteral("Generators"))
                inGeneratorsSection = true;
            continue;
        }

        if (trimmed.isEmpty()) {
            pendingName.clear();
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("The following generators")))
            continue;

        const int eqPos = line.indexOf(QLatin1Char('='));
        if (eqPos >= 0) {
            const QString left = line.left(eqPos).trimmed();
            if (!left.isEmpty()) {
                addGenerator(left);
                pendingName.clear();
            } else if (!pendingName.isEmpty()) {
                addGenerator(pendingName);
                pendingName.clear();
            }
            continue;
        }

        // Handle wrapped two-line generator entries where the name appears alone before "= ..."
        int leadingSpaces = 0;
        while (leadingSpaces < line.size() && line.at(leadingSpaces) == QLatin1Char(' '))
            ++leadingSpaces;
        if (leadingSpaces <= 4 && !trimmed.startsWith(QLatin1Char('-'))
            && !trimmed.startsWith(QStringLiteral("Optional"))
            && !trimmed.endsWith(QLatin1Char('.'))) {
            pendingName = trimmed;
        } else {
            pendingName.clear();
        }
    }

    return generators;
}

QList<VisualStudioInstallation> parseVsWhereJson(
    const QByteArray &json,
    const QStringList &supportedGenerators)
{
    QList<VisualStudioInstallation> installations;
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isArray())
        return installations;

    const QJsonArray array = doc.array();
    installations.reserve(array.size());
    for (const QJsonValue &val : array) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        VisualStudioInstallation inst;
        inst.instanceId = obj.value(QStringLiteral("instanceId")).toString().trimmed();
        inst.displayName = obj.value(QStringLiteral("displayName")).toString().trimmed();
        inst.installationPath = normalizePath(obj.value(QStringLiteral("installationPath")).toString());
        inst.installationVersion = obj.value(QStringLiteral("installationVersion")).toString().trimmed();

        const QVersionNumber parsedVer = QVersionNumber::fromString(inst.installationVersion);
        if (!parsedVer.isNull())
            inst.majorVersion = parsedVer.majorVersion();

        inst.matchedCMakeGenerator = matchVsGeneratorForMajor(inst.majorVersion, supportedGenerators);
        populateVsDiskMetadata(inst);
        installations.append(std::move(inst));
    }

    std::sort(installations.begin(), installations.end(),
              [](const VisualStudioInstallation &a, const VisualStudioInstallation &b) {
                  if (a.majorVersion != b.majorVersion)
                      return a.majorVersion > b.majorVersion;
                  return a.installationVersion > b.installationVersion;
              });
    return installations;
}

TargetArch detectPeArchitecture(const QString &filePath, QString *error)
{
    if (filePath.trimmed().isEmpty()) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "PE file path is empty."));
        return TargetArch::Unknown;
    }
    if (QDir::isAbsolutePath(QDir::fromNativeSeparators(filePath))) {
        if (!safeAbsolutePath(filePath, false, true, error))
            return TargetArch::Unknown;
    } else if (isLinkOrReparsePoint(filePath) || !QFileInfo(filePath).isFile()) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Invalid or unreadable PE file: %1").arg(filePath));
        return TargetArch::Unknown;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Could not open binary to inspect PE header: %1").arg(filePath));
        return TargetArch::Unknown;
    }

    const QByteArray dosHeader = file.read(64);
    if (dosHeader.size() < 64 || dosHeader.at(0) != 'M' || dosHeader.at(1) != 'Z') {
        fail(error, QCoreApplication::translate("BuildEnvironment", "File is not a valid PE binary (missing MZ header): %1").arg(filePath));
        return TargetArch::Unknown;
    }

    const auto readU32LE = [](const QByteArray &bytes, int offset) -> quint32 {
        return static_cast<quint32>(static_cast<unsigned char>(bytes.at(offset)))
            | (static_cast<quint32>(static_cast<unsigned char>(bytes.at(offset + 1))) << 8)
            | (static_cast<quint32>(static_cast<unsigned char>(bytes.at(offset + 2))) << 16)
            | (static_cast<quint32>(static_cast<unsigned char>(bytes.at(offset + 3))) << 24);
    };
    const auto readU16LE = [](const QByteArray &bytes, int offset) -> quint16 {
        return static_cast<quint16>(static_cast<unsigned char>(bytes.at(offset)))
            | static_cast<quint16>(static_cast<unsigned char>(bytes.at(offset + 1)) << 8);
    };

    const quint32 peOffset = readU32LE(dosHeader, 0x3C);
    if (peOffset < 0x40 || peOffset > 16u * 1024u * 1024u
        || static_cast<qint64>(peOffset) + 6 > file.size()) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Invalid PE header offset in binary: %1").arg(filePath));
        return TargetArch::Unknown;
    }

    if (!file.seek(static_cast<qint64>(peOffset))) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Failed to seek to PE header in binary: %1").arg(filePath));
        return TargetArch::Unknown;
    }

    const QByteArray peSigAndMachine = file.read(6);
    if (peSigAndMachine.size() < 6
        || peSigAndMachine.at(0) != 'P'
        || peSigAndMachine.at(1) != 'E'
        || peSigAndMachine.at(2) != '\0'
        || peSigAndMachine.at(3) != '\0') {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Invalid PE signature in binary: %1").arg(filePath));
        return TargetArch::Unknown;
    }

    const quint16 machine = readU16LE(peSigAndMachine, 4);
    switch (machine) {
    case 0x8664: return TargetArch::X64;
    case 0x014c: return TargetArch::X86;
    case 0xAA64: return TargetArch::Arm64;
    default:
        fail(error, QCoreApplication::translate("BuildEnvironment", "Unsupported PE machine architecture (0x%1) in %2")
                        .arg(QString::number(machine, 16), filePath));
        return TargetArch::Unknown;
    }
}

MinGWToolchainInfo inspectMinGWBinDirectory(const QString &binDir)
{
    return inspectMinGWBinDir(binDir, false, QStringLiteral("explicit"),
                              QProcessEnvironment::systemEnvironment());
}

QtKitInfo inspectQtKit(const QString &path, QString *error)
{
    QtKitInfo kit;
    QString err;
    if (!safeAbsolutePath(path, true, false, &err)) {
        kit.error = err;
        fail(error, err);
        return kit;
    }

    const QString cleaned = normalizePath(path);
    QString rootDir;
    QString qt6Dir;

    if (safeAbsolutePath(cleaned + QStringLiteral("/Qt6Config.cmake"), false, true, &err)) {
        qt6Dir = cleaned;
        if (cleaned.endsWith(QStringLiteral("/lib/cmake/Qt6"), PathCase))
            rootDir = normalizePath(cleaned.left(cleaned.size() - QStringLiteral("/lib/cmake/Qt6").size()));
        else
            rootDir = normalizePath(QFileInfo(QFileInfo(QFileInfo(cleaned).absolutePath()).absolutePath()).absolutePath());
    } else if (safeAbsolutePath(cleaned + QStringLiteral("/lib/cmake/Qt6/Qt6Config.cmake"), false, true, &err)) {
        rootDir = cleaned;
        qt6Dir = normalizePath(cleaned + QStringLiteral("/lib/cmake/Qt6"));
    } else if (safeAbsolutePath(cleaned + QStringLiteral("/Qt6/Qt6Config.cmake"), false, true, &err)) {
        qt6Dir = normalizePath(cleaned + QStringLiteral("/Qt6"));
        if (cleaned.endsWith(QStringLiteral("/lib/cmake"), PathCase))
            rootDir = normalizePath(cleaned.left(cleaned.size() - QStringLiteral("/lib/cmake").size()));
        else
            rootDir = normalizePath(QFileInfo(QFileInfo(cleaned).absolutePath()).absolutePath());
    } else {
        kit.error = QCoreApplication::translate("BuildEnvironment", "Qt6Config.cmake was not found under %1.").arg(cleaned);
        fail(error, kit.error);
        return kit;
    }

    if (!safeAbsolutePath(rootDir, true, false, &err)
        || !safeAbsolutePath(qt6Dir, true, false, &err)) {
        kit.error = err;
        fail(error, err);
        return kit;
    }

    const QString kitFolderName = QFileInfo(rootDir).fileName();
    if (isExcludedQtSubdirName(kitFolderName)) {
        kit.error = QCoreApplication::translate("BuildEnvironment", "Non-desktop Qt directory is not supported: %1").arg(rootDir);
        fail(error, kit.error);
        return kit;
    }

    // Qt6WidgetsConfig.cmake lives in lib/cmake/Qt6Widgets/ on standard Qt6 installs,
    // and we also accept lib/cmake/Qt6/Qt6WidgetsConfig.cmake for simplified layouts.
    const QString widgetsStandard = normalizePath(rootDir + QStringLiteral("/lib/cmake/Qt6Widgets/Qt6WidgetsConfig.cmake"));
    const QString widgetsAlt = normalizePath(qt6Dir + QStringLiteral("/Qt6WidgetsConfig.cmake"));
    if (!safeAbsolutePath(widgetsStandard, false, true, &err)
        && !safeAbsolutePath(widgetsAlt, false, true, &err)) {
        kit.error = QCoreApplication::translate("BuildEnvironment", "Qt6WidgetsConfig.cmake was not found for Qt6 kit at %1.").arg(rootDir);
        fail(error, kit.error);
        return kit;
    }

    kit.rootDir = rootDir;
    kit.qt6Dir = qt6Dir;

    const QString binCandidate = normalizePath(rootDir + QStringLiteral("/bin"));
    if (safeAbsolutePath(binCandidate, true, false, &err))
        kit.binDir = binCandidate;

    const QString pluginsCandidate = normalizePath(rootDir + QStringLiteral("/plugins"));
    if (safeAbsolutePath(pluginsCandidate, true, false, &err))
        kit.pluginsDir = pluginsCandidate;

#ifdef Q_OS_WIN
    if (!kit.binDir.isEmpty()) {
        const QString wd = normalizePath(kit.binDir + QStringLiteral("/windeployqt.exe"));
        const QString wd6 = normalizePath(kit.binDir + QStringLiteral("/windeployqt6.exe"));
        if (safeAbsolutePath(wd, false, true, &err))
            kit.windeployqtPath = wd;
        else if (safeAbsolutePath(wd6, false, true, &err))
            kit.windeployqtPath = wd6;
    }
#endif

    // Version detection: Qt6ConfigVersion.cmake -> mkspecs/qconfig.pri -> Qt6Config.cmake -> path
    QByteArray metaBytes;
    if (readSafeSmallFile(qt6Dir + QStringLiteral("/Qt6ConfigVersion.cmake"), MaxMetadataFileBytes, metaBytes, nullptr)) {
        static const QRegularExpression pkgVerRx(QStringLiteral(R"rx(PACKAGE_VERSION\s+"?(\d+\.\d+(?:\.\d+)?)"?)rx"));
        const auto m = pkgVerRx.match(QString::fromUtf8(metaBytes));
        if (m.hasMatch())
            kit.version = QVersionNumber::fromString(m.captured(1));
    }

    QString qconfigText;
    if (readSafeSmallFile(rootDir + QStringLiteral("/mkspecs/qconfig.pri"), MaxMetadataFileBytes, metaBytes, nullptr)) {
        qconfigText = QString::fromUtf8(metaBytes);
        if (kit.version.isNull()) {
            static const QRegularExpression qtVerRx(QStringLiteral(R"(QT_VERSION\s*=\s*(\d+\.\d+(?:\.\d+)?))"));
            const auto m = qtVerRx.match(qconfigText);
            if (m.hasMatch())
                kit.version = QVersionNumber::fromString(m.captured(1));
        }
    }

    QString qt6ConfigText;
    if (readSafeSmallFile(qt6Dir + QStringLiteral("/Qt6Config.cmake"), MaxMetadataFileBytes, metaBytes, nullptr)) {
        qt6ConfigText = QString::fromUtf8(metaBytes);
        if (kit.version.isNull()) {
            static const QRegularExpression cfgVerRx(QStringLiteral(R"rx(Qt6_VERSION\s+"?(\d+\.\d+(?:\.\d+)?)"?)rx"));
            const auto m = cfgVerRx.match(qt6ConfigText);
            if (m.hasMatch())
                kit.version = QVersionNumber::fromString(m.captured(1));
        }
    }

    if (kit.version.isNull())
        kit.version = parseVersionFromText(QFileInfo(rootDir).absolutePath());

    if (!kit.version.isNull() && kit.version.majorVersion() != 6) {
        kit.error = QCoreApplication::translate("BuildEnvironment", "Unsupported Qt major version (%1) at %2; Qt 6 is required.")
                        .arg(kit.version.toString(), rootDir);
        fail(error, kit.error);
        return kit;
    }
    if (!kit.version.isNull())
        kit.versionString = kit.version.toString();

    // ABI detection: import libraries + mkspecs/Qt6Config + directory name, never conflated
    const QString libDir = normalizePath(rootDir + QStringLiteral("/lib"));
    const bool hasMsvcLib = safeAbsolutePath(libDir + QStringLiteral("/Qt6Core.lib"), false, true, nullptr)
        || safeAbsolutePath(libDir + QStringLiteral("/Qt6Cored.lib"), false, true, nullptr);
    const bool hasMingwLib = safeAbsolutePath(libDir + QStringLiteral("/libQt6Core.a"), false, true, nullptr)
        || safeAbsolutePath(libDir + QStringLiteral("/libQt6Core.dll.a"), false, true, nullptr)
        || safeAbsolutePath(libDir + QStringLiteral("/libQt6Cored.a"), false, true, nullptr)
        || safeAbsolutePath(libDir + QStringLiteral("/libQt6Cored.dll.a"), false, true, nullptr);

    ToolchainAbi libAbi = ToolchainAbi::Unknown;
    if (hasMsvcLib && !hasMingwLib)
        libAbi = ToolchainAbi::Msvc;
    else if (hasMingwLib && !hasMsvcLib)
        libAbi = ToolchainAbi::MinGW;

    ToolchainAbi metaAbi = inferAbiFromText(qconfigText);
    if (metaAbi == ToolchainAbi::Unknown)
        metaAbi = inferAbiFromText(qt6ConfigText);
    const ToolchainAbi nameAbi = inferAbiFromText(kitFolderName);

    if (hasMsvcLib && hasMingwLib) {
        kit.abi = ToolchainAbi::Unknown;
    } else if (libAbi != ToolchainAbi::Unknown) {
        if (nameAbi != ToolchainAbi::Unknown && nameAbi != libAbi)
            kit.abi = ToolchainAbi::Unknown;
        else
            kit.abi = libAbi;
    } else if (metaAbi != ToolchainAbi::Unknown) {
        if (nameAbi != ToolchainAbi::Unknown && nameAbi != metaAbi)
            kit.abi = ToolchainAbi::Unknown;
        else
            kit.abi = metaAbi;
    } else {
        kit.abi = nameAbi;
    }

    // Architecture detection: PE header of bin/Qt6Core.dll first, then qconfig.pri / dir name
    if (!kit.binDir.isEmpty()) {
        const QString coreDll = normalizePath(kit.binDir + QStringLiteral("/Qt6Core.dll"));
        const QString coreDebugDll = normalizePath(kit.binDir + QStringLiteral("/Qt6Cored.dll"));
        if (safeAbsolutePath(coreDll, false, true, nullptr))
            kit.arch = detectPeArchitecture(coreDll);
        else if (safeAbsolutePath(coreDebugDll, false, true, nullptr))
            kit.arch = detectPeArchitecture(coreDebugDll);
    }
    if (kit.arch == TargetArch::Unknown && !qconfigText.isEmpty()) {
        static const QRegularExpression archRx(QStringLiteral(R"(QT_ARCH\s*=\s*([A-Za-z0-9_]+))"));
        const auto m = archRx.match(qconfigText);
        if (m.hasMatch())
            kit.arch = archFromPlatformOrName(m.captured(1));
    }
    if (kit.arch == TargetArch::Unknown)
        kit.arch = archFromPlatformOrName(kitFolderName);

    kit.valid = true;
    const QString verLabel = kit.versionString.isEmpty() ? QStringLiteral("6") : kit.versionString;
    kit.displayName = QStringLiteral("Qt %1 (%2 %3)")
                          .arg(verLabel, abiDisplayName(kit.abi), archDisplayName(kit.arch));
    return kit;
}

QList<ToolchainPreset> buildPresets(const BuildEnvironmentSnapshot &snapshot)
{
    QList<ToolchainPreset> presets;
    if (!snapshot.cmake.found || !snapshot.cmake.supportedVersion)
        return presets;

    const bool supportsNinja = cmakeSupportsGenerator(snapshot.cmake, QStringLiteral("Ninja"));
    const bool supportsMinGWMake = cmakeSupportsGenerator(snapshot.cmake, QStringLiteral("MinGW Makefiles"));

    struct ScoredPreset
    {
        ToolchainPreset preset;
        int sourceRank = 0;
        int tierScore = 0;
        int vsMajor = 0;
    };
    QList<ScoredPreset> scored;
    QSet<QString> seenIds;

    auto sourceRankForKit = [](const QtKitInfo &kit) {
        if (kit.source == QStringLiteral("explicit")) return 3;
        if (kit.source == QStringLiteral("environment")) return 2;
        return 1;
    };

    for (const QtKitInfo &kit : snapshot.qtKits) {
        if (!kit.valid || kit.abi == ToolchainAbi::Unknown || kit.arch == TargetArch::Unknown)
            continue;

        if (kit.abi == ToolchainAbi::Msvc) {
            const QString platform = cmakePlatformForArch(kit.arch);
            for (const VisualStudioInstallation &vs : snapshot.visualStudios) {
                if (!vs.isValid || !vs.hasVcTools)
                    continue;
                if (!vs.availableArchitectures.isEmpty() && !vs.availableArchitectures.contains(kit.arch))
                    continue;

                // 1. MSVC Qt6 + matching Visual Studio generator (multi-config)
                if (!vs.matchedCMakeGenerator.isEmpty() && !platform.isEmpty()
                    && cmakeSupportsGenerator(snapshot.cmake, vs.matchedCMakeGenerator)) {
                    ToolchainPreset p;
                    p.abi = ToolchainAbi::Msvc;
                    p.arch = kit.arch;
                    p.generatorKind = GeneratorKind::VisualStudio;
                    p.generatorName = vs.matchedCMakeGenerator;
                    p.generatorPlatform = platform;
                    p.isMultiConfig = true;
                    p.defaultBuildConfiguration = QStringLiteral("Release");
                    p.qtKit = kit;
                    p.vsInstallationPath = vs.installationPath;
                    p.vcvarsallPath = vs.vcvarsallPath;
                    p.requiresVcvarsCapture = false;
                    p.hasWindeployqt = !kit.windeployqtPath.isEmpty();
                    p.id = QStringLiteral("msvc-vs%1-%2-%3")
                               .arg(vs.majorVersion)
                               .arg(archDisplayName(kit.arch).toLower(),
                                    QFileInfo(kit.rootDir).fileName().toLower() + QLatin1Char('-') + kit.versionString);
                    p.displayName = QStringLiteral("%1 + %2 (%3)")
                                        .arg(kit.displayName, vs.matchedCMakeGenerator, platform);
                    p.description = QCoreApplication::translate("BuildEnvironment", "Multi-config Visual Studio build (%1)").arg(vs.displayName);

                    if (!seenIds.contains(p.id)) {
                        seenIds.insert(p.id);
                        scored.append({p, sourceRankForKit(kit), presetTierScore(p, false), vs.majorVersion});
                    }
                }

                // 2. MSVC Qt6 + VS vcvarsall + Ninja (single-config)
                const QString ninjaExe = snapshot.ninja.found ? snapshot.ninja.executablePath : vs.bundledNinjaPath;
                if (supportsNinja && !vs.vcvarsallPath.isEmpty() && !ninjaExe.isEmpty()) {
                    ToolchainPreset p;
                    p.abi = ToolchainAbi::Msvc;
                    p.arch = kit.arch;
                    p.generatorKind = GeneratorKind::Ninja;
                    p.generatorName = QStringLiteral("Ninja");
                    p.isMultiConfig = false;
                    p.defaultBuildConfiguration = QStringLiteral("Release");
                    p.qtKit = kit;
                    p.vsInstallationPath = vs.installationPath;
                    p.vcvarsallPath = vs.vcvarsallPath;
                    p.ninjaPath = ninjaExe;
                    p.requiresVcvarsCapture = true;
                    p.hasWindeployqt = !kit.windeployqtPath.isEmpty();
                    p.id = QStringLiteral("msvc-ninja-vs%1-%2-%3")
                               .arg(vs.majorVersion)
                               .arg(archDisplayName(kit.arch).toLower(),
                                    QFileInfo(kit.rootDir).fileName().toLower() + QLatin1Char('-') + kit.versionString);
                    p.displayName = QStringLiteral("%1 + Ninja (MSVC %2)")
                                        .arg(kit.displayName, vs.displayName.isEmpty() ? QString::number(vs.majorVersion) : vs.displayName);
                    p.description = QCoreApplication::translate("BuildEnvironment", "Single-config Ninja build using Visual Studio environment");

                    if (!seenIds.contains(p.id)) {
                        seenIds.insert(p.id);
                        scored.append({p, sourceRankForKit(kit), presetTierScore(p, false), vs.majorVersion});
                    }
                }
            }
        } else if (kit.abi == ToolchainAbi::MinGW) {
            for (const MinGWToolchainInfo &mingw : snapshot.mingwToolchains) {
                if (!mingw.valid || mingw.arch != kit.arch || mingw.gxxPath.isEmpty())
                    continue;

                // 3. MinGW Qt6 + MinGW + Ninja
                if (supportsNinja && snapshot.ninja.found && !snapshot.ninja.executablePath.isEmpty()) {
                    ToolchainPreset p;
                    p.abi = ToolchainAbi::MinGW;
                    p.arch = kit.arch;
                    p.generatorKind = GeneratorKind::Ninja;
                    p.generatorName = QStringLiteral("Ninja");
                    p.isMultiConfig = false;
                    p.defaultBuildConfiguration = QStringLiteral("Release");
                    p.qtKit = kit;
                    p.mingwBinDir = mingw.binDir;
                    p.gxxPath = mingw.gxxPath;
                    p.makePath = mingw.makePath;
                    p.ninjaPath = snapshot.ninja.executablePath;
                    p.requiresVcvarsCapture = false;
                    p.hasWindeployqt = !kit.windeployqtPath.isEmpty();
                    p.id = QStringLiteral("mingw-ninja-%1-%2-%3")
                               .arg(archDisplayName(kit.arch).toLower(),
                                    mingw.fromQtTools ? QStringLiteral("qttools") : QStringLiteral("sys"),
                                    QFileInfo(kit.rootDir).fileName().toLower() + QLatin1Char('-') + kit.versionString);
                    p.displayName = QStringLiteral("%1 + %2 + Ninja").arg(kit.displayName, mingw.displayName);
                    p.description = QCoreApplication::translate("BuildEnvironment", "Single-config Ninja build with matching MinGW toolchain");

                    if (!seenIds.contains(p.id)) {
                        seenIds.insert(p.id);
                        scored.append({p, sourceRankForKit(kit), presetTierScore(p, mingw.fromQtTools), 0});
                    }
                }

                // 4. MinGW Qt6 + MinGW + MinGW Makefiles
                if (supportsMinGWMake && !mingw.makePath.isEmpty()) {
                    ToolchainPreset p;
                    p.abi = ToolchainAbi::MinGW;
                    p.arch = kit.arch;
                    p.generatorKind = GeneratorKind::MinGWMakefiles;
                    p.generatorName = QStringLiteral("MinGW Makefiles");
                    p.isMultiConfig = false;
                    p.defaultBuildConfiguration = QStringLiteral("Release");
                    p.qtKit = kit;
                    p.mingwBinDir = mingw.binDir;
                    p.gxxPath = mingw.gxxPath;
                    p.makePath = mingw.makePath;
                    p.requiresVcvarsCapture = false;
                    p.hasWindeployqt = !kit.windeployqtPath.isEmpty();
                    p.id = QStringLiteral("mingw-make-%1-%2-%3")
                               .arg(archDisplayName(kit.arch).toLower(),
                                    mingw.fromQtTools ? QStringLiteral("qttools") : QStringLiteral("sys"),
                                    QFileInfo(kit.rootDir).fileName().toLower() + QLatin1Char('-') + kit.versionString);
                    p.displayName = QStringLiteral("%1 + %2 + MinGW Makefiles").arg(kit.displayName, mingw.displayName);
                    p.description = QCoreApplication::translate("BuildEnvironment", "Single-config MinGW Makefiles build");

                    if (!seenIds.contains(p.id)) {
                        seenIds.insert(p.id);
                        scored.append({p, sourceRankForKit(kit), presetTierScore(p, mingw.fromQtTools), 0});
                    }
                }
            }
        }
    }

    std::sort(scored.begin(), scored.end(), [](const ScoredPreset &a, const ScoredPreset &b) {
        if (a.sourceRank != b.sourceRank)
            return a.sourceRank > b.sourceRank;
        if (a.preset.hasWindeployqt != b.preset.hasWindeployqt)
            return a.preset.hasWindeployqt;
        if (a.preset.qtKit.version != b.preset.qtKit.version)
            return a.preset.qtKit.version > b.preset.qtKit.version;
        if (a.tierScore != b.tierScore)
            return a.tierScore > b.tierScore;
        if (a.vsMajor != b.vsMajor)
            return a.vsMajor > b.vsMajor;
        if (archPreferenceScore(a.preset.arch) != archPreferenceScore(b.preset.arch))
            return archPreferenceScore(a.preset.arch) > archPreferenceScore(b.preset.arch);
        return a.preset.id < b.preset.id;
    });

    presets.reserve(scored.size());
    for (int i = 0; i < scored.size(); ++i) {
        ToolchainPreset p = std::move(scored[i].preset);
        p.recommended = (i == 0);
        presets.append(std::move(p));
    }
    return presets;
}

BuildEnvironmentSnapshot detect(const DetectionOptions &options)
{
    BuildEnvironmentSnapshot snapshot;
    const QStringList qtRoots = standardQtRoots(options);

    snapshot.cmake = detectCMake(options, qtRoots);
    snapshot.visualStudios = detectVisualStudios(options, snapshot.cmake.supportedGenerators, snapshot.diagnostics);
    snapshot.qtKits = detectQtKits(options, qtRoots, snapshot.diagnostics);
    snapshot.mingwToolchains = detectMinGWToolchains(options, qtRoots);
    snapshot.ninja = detectNinja(options, qtRoots, snapshot.visualStudios);
    snapshot.presets = buildPresets(snapshot);
    return snapshot;
}

CMakeCacheSummary parseCMakeCacheContent(const QByteArray &content)
{
    CMakeCacheSummary summary;
    summary.exists = true;
    summary.readable = true;

    QString cxxCompilerId;
    QString sizeofVoidP;
    QString systemProcessor;

    const QList<QByteArray> lines = content.split('\n');
    for (QByteArray rawLine : lines) {
        if (rawLine.endsWith('\r'))
            rawLine.chop(1);
        const QByteArray trimmed = rawLine.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith('#') || trimmed.startsWith("//"))
            continue;

        const int eqIndex = trimmed.indexOf('=');
        if (eqIndex <= 0)
            continue;
        const QByteArray left = trimmed.left(eqIndex);
        const int colonIndex = left.indexOf(':');
        if (colonIndex <= 0)
            continue;

        const QString key = QString::fromUtf8(left.left(colonIndex));
        const QString value = QString::fromUtf8(trimmed.mid(eqIndex + 1)).trimmed();
        const bool isNotFound = value.endsWith(QStringLiteral("-NOTFOUND"), Qt::CaseInsensitive);

        if (key == QStringLiteral("CMAKE_HOME_DIRECTORY")) {
            summary.sourceDirectory = normalizePath(value);
        } else if (key == QStringLiteral("CMAKE_PROJECT_NAME")) {
            summary.projectName = value;
        } else if (key == QStringLiteral("CMAKE_GENERATOR")) {
            summary.generator = value;
        } else if (key == QStringLiteral("CMAKE_GENERATOR_PLATFORM")) {
            summary.generatorPlatform = value;
        } else if (key == QStringLiteral("CMAKE_CONFIGURATION_TYPES")) {
            summary.configurationTypes = value.split(QLatin1Char(';'), Qt::SkipEmptyParts);
        } else if (key == QStringLiteral("CMAKE_BUILD_TYPE")) {
            summary.buildType = value;
        } else if (key == QStringLiteral("Qt6_DIR") && !isNotFound) {
            summary.qt6Dir = normalizePath(value);
        } else if (key == QStringLiteral("CMAKE_CXX_COMPILER") && !isNotFound) {
            summary.cxxCompiler = normalizePath(value);
        } else if (key == QStringLiteral("CMAKE_MAKE_PROGRAM") && !isNotFound) {
            summary.makeProgram = normalizePath(value);
        } else if (key == QStringLiteral("CMAKE_RUNTIME_OUTPUT_DIRECTORY") && !value.isEmpty()) {
            summary.runtimeOutputDirectory = normalizePath(value);
        } else if (key == QStringLiteral("EXECUTABLE_OUTPUT_PATH") && !value.isEmpty()) {
            summary.executableOutputPath = normalizePath(value);
        } else if (key == QStringLiteral("CMAKE_EXECUTABLE_SUFFIX")) {
            summary.executableSuffix = value;
        } else if (key == QStringLiteral("CMAKE_EXECUTABLE_PREFIX")) {
            summary.executablePrefix = value;
        } else if (key == QStringLiteral("CMAKE_CXX_COMPILER_ID")) {
            cxxCompilerId = value;
        } else if (key == QStringLiteral("CMAKE_SIZEOF_VOID_P")) {
            sizeofVoidP = value;
        } else if (key == QStringLiteral("CMAKE_SYSTEM_PROCESSOR")) {
            systemProcessor = value;
        }
    }

    // Infer ABI
    const GeneratorKind genKind = generatorKindFromName(summary.generator);
    if (genKind == GeneratorKind::VisualStudio)
        summary.inferredAbi = ToolchainAbi::Msvc;
    else if (genKind == GeneratorKind::MinGWMakefiles)
        summary.inferredAbi = ToolchainAbi::MinGW;

    if (summary.inferredAbi == ToolchainAbi::Unknown) {
        if (cxxCompilerId.compare(QStringLiteral("MSVC"), Qt::CaseInsensitive) == 0)
            summary.inferredAbi = ToolchainAbi::Msvc;
        else if (cxxCompilerId.compare(QStringLiteral("GNU"), Qt::CaseInsensitive) == 0)
            summary.inferredAbi = ToolchainAbi::MinGW;
    }
    if (summary.inferredAbi == ToolchainAbi::Unknown)
        summary.inferredAbi = inferAbiFromText(summary.cxxCompiler);
    if (summary.inferredAbi == ToolchainAbi::Unknown)
        summary.inferredAbi = inferAbiFromText(summary.qt6Dir);

    // Infer Arch
    summary.inferredArch = archFromPlatformOrName(summary.generatorPlatform);
    if (summary.inferredArch == TargetArch::Unknown)
        summary.inferredArch = archFromPlatformOrName(summary.cxxCompiler);
    if (summary.inferredArch == TargetArch::Unknown)
        summary.inferredArch = archFromPlatformOrName(summary.qt6Dir);
    if (summary.inferredArch == TargetArch::Unknown)
        summary.inferredArch = archFromPlatformOrName(systemProcessor);
    if (summary.inferredArch == TargetArch::Unknown) {
        if (sizeofVoidP == QStringLiteral("8"))
            summary.inferredArch = TargetArch::X64;
        else if (sizeofVoidP == QStringLiteral("4"))
            summary.inferredArch = TargetArch::X86;
    }

    return summary;
}

CMakeCacheSummary inspectCMakeCache(const QString &buildDirectory)
{
    CMakeCacheSummary summary;
    if (buildDirectory.trimmed().isEmpty()) {
        summary.unsafePath = true;
        summary.error = QCoreApplication::translate("BuildEnvironment", "Build directory path is empty.");
        return summary;
    }

    QString err;
    if (!safeAbsolutePath(buildDirectory, false, false, &err)) {
        summary.unsafePath = true;
        summary.error = err;
        return summary;
    }

    const QString cleanedBuild = normalizePath(buildDirectory);
    if (!QFileInfo(cleanedBuild).exists()) {
        summary.exists = false;
        return summary;
    }
    if (!QFileInfo(cleanedBuild).isDir()) {
        summary.unsafePath = true;
        summary.error = QCoreApplication::translate("BuildEnvironment", "Build path is not a directory: %1").arg(cleanedBuild);
        return summary;
    }

    const QString cachePath = normalizePath(cleanedBuild + QStringLiteral("/CMakeCache.txt"));
    summary.cacheFilePath = cachePath;
    if (!QFileInfo::exists(cachePath)) {
        summary.exists = false;
        return summary;
    }

    summary.exists = true;
    if (isLinkOrReparsePoint(cachePath) || !QFileInfo(cachePath).isFile()) {
        summary.unsafePath = true;
        summary.error = QCoreApplication::translate("BuildEnvironment", "CMakeCache.txt must be a regular file without symbolic links or reparse points.");
        return summary;
    }

    QByteArray content;
    if (!readSafeSmallFile(cachePath, MaxCacheFileBytes, content, &err)) {
        summary.readable = false;
        summary.error = err;
        return summary;
    }

    summary = parseCMakeCacheContent(content);
    summary.cacheFilePath = cachePath;
    return summary;
}

QString suggestNewBuildDirectory(const QString &buildDirectory, const QString &suffixHint)
{
    const QString cleaned = normalizePath(buildDirectory);
    if (cleaned.isEmpty())
        return {};

    const QFileInfo info(cleaned);
    const QString parentDir = normalizePath(info.absolutePath());
    const QString baseName = info.fileName();
    if (parentDir.isEmpty() || baseName.isEmpty())
        return {};

    const QString suffix = sanitizeSuffixHint(suffixHint);
    const QString baseCandidate = normalizePath(parentDir + QLatin1Char('/') + baseName + QLatin1Char('-') + suffix);
    if (!QFileInfo::exists(baseCandidate))
        return baseCandidate;

    for (int i = 2; i < 10000; ++i) {
        const QString numbered = QStringLiteral("%1-%2").arg(baseCandidate).arg(i);
        if (!QFileInfo::exists(numbered))
            return numbered;
    }
    return baseCandidate + QStringLiteral("-new");
}

CacheConflictReport detectCacheConflict(
    const CMakeCacheSummary &cache,
    const QString &targetSourceDir,
    const QString &targetGenerator,
    const QString &targetPlatform,
    ToolchainAbi targetAbi,
    TargetArch targetArch,
    const QString &targetQt6Dir,
    const QString &targetBuildType,
    const QString &buildDirectory)
{
    CacheConflictReport report;
    auto addConflict = [&report](CacheConflictKind kind, const QString &reason) {
        report.hasConflict = true;
        if (!report.kinds.contains(kind))
            report.kinds.append(kind);
        report.reasons.append(reason);
    };

    if (cache.unsafePath) {
        addConflict(CacheConflictKind::UnsafeCachePath,
                    cache.error.isEmpty()
                        ? QCoreApplication::translate("BuildEnvironment", "Existing build directory or CMakeCache.txt failed path safety checks.")
                        : cache.error);
    } else if (!cache.exists) {
        return report;
    } else if (!cache.readable) {
        addConflict(CacheConflictKind::UnreadableCache,
                    cache.error.isEmpty()
                        ? QCoreApplication::translate("BuildEnvironment", "Existing CMakeCache.txt could not be read.")
                        : cache.error);
    } else {
        if (!targetSourceDir.trimmed().isEmpty() && !cache.sourceDirectory.isEmpty()
            && !samePath(targetSourceDir, cache.sourceDirectory)) {
            addConflict(CacheConflictKind::SourceDirectoryMismatch,
                        QCoreApplication::translate("BuildEnvironment", "CMakeCache.txt belongs to a different source directory (%1 instead of %2).")
                            .arg(cache.sourceDirectory, normalizePath(targetSourceDir)));
        }

        if (!targetGenerator.trimmed().isEmpty() && !cache.generator.isEmpty()
            && cache.generator.compare(targetGenerator.trimmed(), Qt::CaseInsensitive) != 0) {
            addConflict(CacheConflictKind::GeneratorMismatch,
                        QCoreApplication::translate("BuildEnvironment", "CMakeCache.txt uses generator \"%1\", which conflicts with \"%2\".")
                            .arg(cache.generator, targetGenerator.trimmed()));
        }

        if (!targetPlatform.trimmed().isEmpty() && !cache.generatorPlatform.isEmpty()) {
            const TargetArch targetPlatArch = archFromPlatformOrName(targetPlatform);
            const TargetArch cachePlatArch = archFromPlatformOrName(cache.generatorPlatform);
            const bool platformMismatch = (targetPlatArch != TargetArch::Unknown && cachePlatArch != TargetArch::Unknown)
                ? (targetPlatArch != cachePlatArch)
                : (cache.generatorPlatform.compare(targetPlatform.trimmed(), Qt::CaseInsensitive) != 0);
            if (platformMismatch) {
                addConflict(CacheConflictKind::PlatformMismatch,
                            QCoreApplication::translate("BuildEnvironment", "CMakeCache.txt uses platform \"%1\", which conflicts with \"%2\".")
                                .arg(cache.generatorPlatform, targetPlatform.trimmed()));
            }
        }

        if (targetAbi != ToolchainAbi::Unknown && cache.inferredAbi != ToolchainAbi::Unknown
            && targetAbi != cache.inferredAbi) {
            addConflict(CacheConflictKind::AbiMismatch,
                        QCoreApplication::translate("BuildEnvironment", "CMakeCache.txt was configured for %1, which conflicts with %2.")
                            .arg(abiDisplayName(cache.inferredAbi), abiDisplayName(targetAbi)));
        }

        if (targetArch != TargetArch::Unknown && cache.inferredArch != TargetArch::Unknown
            && targetArch != cache.inferredArch) {
            addConflict(CacheConflictKind::ArchMismatch,
                        QCoreApplication::translate("BuildEnvironment", "CMakeCache.txt targets %1, which conflicts with %2.")
                            .arg(archDisplayName(cache.inferredArch), archDisplayName(targetArch)));
        }

        if (!targetQt6Dir.trimmed().isEmpty() && !cache.qt6Dir.isEmpty()) {
            const QString normTargetQt = normalizeQt6DirForCompare(targetQt6Dir);
            const QString normCacheQt = normalizeQt6DirForCompare(cache.qt6Dir);
            if (!samePath(normTargetQt, normCacheQt)) {
                addConflict(CacheConflictKind::Qt6DirMismatch,
                            QCoreApplication::translate("BuildEnvironment", "CMakeCache.txt points to a different Qt6_DIR (%1 instead of %2).")
                                .arg(cache.qt6Dir, normTargetQt));
            }
        }

        if (!cache.isMultiConfig()
            && !targetBuildType.trimmed().isEmpty()
            && !cache.buildType.isEmpty()
            && cache.buildType.compare(targetBuildType.trimmed(), Qt::CaseInsensitive) != 0) {
            addConflict(CacheConflictKind::BuildTypeMismatch,
                        QCoreApplication::translate("BuildEnvironment", "Single-config CMakeCache.txt uses build type \"%1\", which conflicts with \"%2\".")
                            .arg(cache.buildType, targetBuildType.trimmed()));
        }
    }

    if (report.hasConflict) {
        QString effectiveBuildDir = normalizePath(buildDirectory);
        if (effectiveBuildDir.isEmpty() && !cache.cacheFilePath.isEmpty())
            effectiveBuildDir = normalizePath(QFileInfo(cache.cacheFilePath).absolutePath());
        if (!effectiveBuildDir.isEmpty()) {
            QStringList hintParts;
            if (targetAbi != ToolchainAbi::Unknown)
                hintParts.append(abiDisplayName(targetAbi));
            if (targetArch != TargetArch::Unknown)
                hintParts.append(archDisplayName(targetArch));
            if (!targetBuildType.trimmed().isEmpty() && !isMultiConfigGeneratorName(targetGenerator))
                hintParts.append(targetBuildType.trimmed());
            report.suggestedNewBuildDirectory = suggestNewBuildDirectory(
                effectiveBuildDir, hintParts.join(QLatin1Char('-')));
        }
    }

    return report;
}

CacheConflictReport detectManualCacheConflict(
    const QString &sourceDirectory,
    const QString &buildDirectory,
    const QStringList &configureArguments)
{
    const auto cache = inspectCMakeCache(buildDirectory);
    const auto generator = extractConfigureOptionValue(configureArguments, QStringLiteral("-G"));
    const auto platform = extractConfigureOptionValue(configureArguments, QStringLiteral("-A"));
    auto buildType = extractCMakeDefineValue(configureArguments, QStringLiteral("CMAKE_BUILD_TYPE"));
    if (cache.isMultiConfig() || isMultiConfigGeneratorName(generator) || !isValidBuildConfigurationName(buildType))
        buildType.clear();

    // CMAKE_PREFIX_PATH is a search list for many packages. It does not pin
    // Qt, even if it contains only one entry. Compare only explicit paths.
    auto qt6Dir = extractCMakeDefineValue(configureArguments, QStringLiteral("Qt6_DIR"));
    if (!QDir::isAbsolutePath(qt6Dir) || qt6Dir.contains(QLatin1Char(';'))
        || qt6Dir.endsWith(QStringLiteral("-NOTFOUND"), Qt::CaseInsensitive))
        qt6Dir.clear();

    return detectCacheConflict(cache, sourceDirectory, generator, platform,
                               ToolchainAbi::Unknown, TargetArch::Unknown,
                               qt6Dir, buildType, buildDirectory);
}

AbiValidationResult validateAbiCompatibility(
    const QString &generator,
    const QString &generatorPlatform,
    const QtKitInfo *qtKit,
    const QString &cxxCompilerPath,
    ToolchainAbi compilerAbiHint,
    TargetArch compilerArchHint)
{
    AbiValidationResult res;

    const GeneratorKind genKind = generatorKindFromName(generator);
    ToolchainAbi generatorAbi = ToolchainAbi::Unknown;
    if (genKind == GeneratorKind::VisualStudio)
        generatorAbi = ToolchainAbi::Msvc;
    else if (genKind == GeneratorKind::MinGWMakefiles)
        generatorAbi = ToolchainAbi::MinGW;

    const TargetArch platformArch = archFromPlatformOrName(generatorPlatform);

    ToolchainAbi compilerAbi = compilerAbiHint;
    if (compilerAbi == ToolchainAbi::Unknown && !cxxCompilerPath.trimmed().isEmpty())
        compilerAbi = inferAbiFromText(cxxCompilerPath);

    TargetArch compilerArch = compilerArchHint;
    if (compilerArch == TargetArch::Unknown && !cxxCompilerPath.trimmed().isEmpty()) {
        if (QFileInfo(cxxCompilerPath).isFile())
            compilerArch = detectPeArchitecture(cxxCompilerPath);
        if (compilerArch == TargetArch::Unknown)
            compilerArch = archFromPlatformOrName(cxxCompilerPath);
    }

    const ToolchainAbi qtAbi = (qtKit && qtKit->valid) ? qtKit->abi : ToolchainAbi::Unknown;
    const TargetArch qtArch = (qtKit && qtKit->valid) ? qtKit->arch : TargetArch::Unknown;

    auto mismatch = [&res](const QString &message) {
        res.compatible = false;
        res.failureCategory = BuildFailureCategory::AbiMismatch;
        res.error = message;
        return res;
    };

    if (generatorAbi != ToolchainAbi::Unknown && qtAbi != ToolchainAbi::Unknown && generatorAbi != qtAbi) {
        return mismatch(QCoreApplication::translate("BuildEnvironment", "Toolchain ABI mismatch: generator \"%1\" uses %2, but the selected Qt6 kit uses %3.")
                            .arg(generator, abiDisplayName(generatorAbi), abiDisplayName(qtAbi)));
    }

    if (generatorAbi != ToolchainAbi::Unknown && compilerAbi != ToolchainAbi::Unknown && generatorAbi != compilerAbi) {
        return mismatch(QCoreApplication::translate("BuildEnvironment", "Toolchain ABI mismatch: generator \"%1\" uses %2, but the C++ compiler uses %3.")
                            .arg(generator, abiDisplayName(generatorAbi), abiDisplayName(compilerAbi)));
    }

    if (compilerAbi != ToolchainAbi::Unknown && qtAbi != ToolchainAbi::Unknown && compilerAbi != qtAbi) {
        return mismatch(QCoreApplication::translate("BuildEnvironment", "Toolchain ABI mismatch: the C++ compiler uses %1, but the selected Qt6 kit uses %2.")
                            .arg(abiDisplayName(compilerAbi), abiDisplayName(qtAbi)));
    }

    if (platformArch != TargetArch::Unknown && qtArch != TargetArch::Unknown && platformArch != qtArch) {
        return mismatch(QCoreApplication::translate("BuildEnvironment", "Target architecture mismatch: generator platform \"%1\" (%2) does not match Qt6 kit architecture %3.")
                            .arg(generatorPlatform, archDisplayName(platformArch), archDisplayName(qtArch)));
    }

    if (compilerArch != TargetArch::Unknown && qtArch != TargetArch::Unknown && compilerArch != qtArch) {
        return mismatch(QCoreApplication::translate("BuildEnvironment", "Target architecture mismatch: compiler targets %1, but the selected Qt6 kit targets %2.")
                            .arg(archDisplayName(compilerArch), archDisplayName(qtArch)));
    }

    if (platformArch != TargetArch::Unknown && compilerArch != TargetArch::Unknown && platformArch != compilerArch) {
        return mismatch(QCoreApplication::translate("BuildEnvironment", "Target architecture mismatch: generator platform \"%1\" (%2) does not match compiler architecture %3.")
                            .arg(generatorPlatform, archDisplayName(platformArch), archDisplayName(compilerArch)));
    }

    return res;
}

ResolvedBuildPlan resolveBuildPlan(
    const QString &sourceDirectory,
    const QString &buildDirectory,
    const ExplicitBuildSettings &explicitSettings,
    const BuildEnvironmentSnapshot &snapshot)
{
    ResolvedBuildPlan plan;
    auto failPlan = [&plan](BuildFailureCategory category, const QString &message) {
        plan.valid = false;
        plan.failureCategory = category;
        plan.error = message;
        return plan;
    };

    // 1. CMake executable resolution (explicit settings have top priority)
    const QString explicitCMake = explicitSettings.cmakeExecutable.trimmed();
    if (!explicitCMake.isEmpty()) {
        plan.cmakeExecutable = explicitCMake;
        if (snapshot.cmake.found && snapshot.cmake.source == QStringLiteral("explicit")
            && !snapshot.cmake.executablePath.isEmpty()
            && samePath(snapshot.cmake.executablePath, explicitCMake))
            plan.cmakeExecutable = snapshot.cmake.executablePath;
        if (snapshot.cmake.source == QStringLiteral("explicit")) {
            if (!snapshot.cmake.found)
                return failPlan(BuildFailureCategory::MissingCMake,
                                snapshot.cmake.error.isEmpty()
                                    ? QCoreApplication::translate("BuildEnvironment", "Configured CMake executable was not found: %1").arg(explicitCMake)
                                    : snapshot.cmake.error);
            if (!snapshot.cmake.supportedVersion)
                return failPlan(BuildFailureCategory::UnsupportedCMakeVersion,
                                snapshot.cmake.error.isEmpty()
                                    ? QCoreApplication::translate("BuildEnvironment", "Configured CMake version is not supported.")
                                    : snapshot.cmake.error);
        }
    } else {
        if (!snapshot.cmake.found)
            return failPlan(BuildFailureCategory::MissingCMake,
                            snapshot.cmake.error.isEmpty()
                                ? QCoreApplication::translate("BuildEnvironment", "CMake was not found. Install CMake 3.22+ or configure its path.")
                                : snapshot.cmake.error);
        if (!snapshot.cmake.supportedVersion)
            return failPlan(BuildFailureCategory::UnsupportedCMakeVersion,
                            snapshot.cmake.error.isEmpty()
                                ? QCoreApplication::translate("BuildEnvironment", "CMake %1 is too old; version 3.22 or higher is required.")
                                      .arg(snapshot.cmake.versionString)
                                : snapshot.cmake.error);
        plan.cmakeExecutable = snapshot.cmake.executablePath;
    }

    // Extract any explicit overrides embedded inside extraConfigureArguments
    const QString extraGen = extractConfigureOptionValue(explicitSettings.extraConfigureArguments, QStringLiteral("-G"));
    const QString extraPlatform = extractConfigureOptionValue(explicitSettings.extraConfigureArguments, QStringLiteral("-A"));
    const QString extraBuildType = extractCMakeDefineValue(explicitSettings.extraConfigureArguments, QStringLiteral("CMAKE_BUILD_TYPE"));
    const QString extraPrefixPath = extractCMakeDefineValue(explicitSettings.extraConfigureArguments, QStringLiteral("CMAKE_PREFIX_PATH"));
    const QString extraQt6Dir = extractCMakeDefineValue(explicitSettings.extraConfigureArguments, QStringLiteral("Qt6_DIR"));
    const QString extraMakeProgram = extractCMakeDefineValue(explicitSettings.extraConfigureArguments, QStringLiteral("CMAKE_MAKE_PROGRAM"));
    const QString extraCxxCompiler = extractCMakeDefineValue(explicitSettings.extraConfigureArguments, QStringLiteral("CMAKE_CXX_COMPILER"));

    // 2. Choose baseline preset (only as fallback beneath explicit settings)
    const ToolchainPreset *chosenPreset = nullptr;
    if (!explicitSettings.selectedPresetId.trimmed().isEmpty()) {
        for (const ToolchainPreset &preset : snapshot.presets) {
            if (preset.id == explicitSettings.selectedPresetId.trimmed()) {
                chosenPreset = &preset;
                break;
            }
        }
    }
    if (!chosenPreset && !snapshot.presets.isEmpty()) {
        const QString desiredGen = !extraGen.isEmpty() ? extraGen : explicitSettings.generator.trimmed();
        const QString desiredQt = !explicitSettings.qtPrefixPath.trimmed().isEmpty()
            ? explicitSettings.qtPrefixPath.trimmed()
            : (!extraQt6Dir.isEmpty() ? extraQt6Dir : extraPrefixPath);

        for (const ToolchainPreset &preset : snapshot.presets) {
            const bool genMatches = desiredGen.isEmpty()
                || preset.generatorName.compare(desiredGen, Qt::CaseInsensitive) == 0;
            const bool qtMatches = desiredQt.isEmpty()
                || samePath(preset.qtKit.rootDir, desiredQt)
                || samePath(preset.qtKit.qt6Dir, desiredQt)
                || samePath(normalizeQt6DirForCompare(preset.qtKit.qt6Dir), normalizeQt6DirForCompare(desiredQt));
            if (genMatches && qtMatches) {
                chosenPreset = &preset;
                break;
            }
        }
        if (!chosenPreset && desiredGen.isEmpty() && desiredQt.isEmpty())
            chosenPreset = &snapshot.presets.first();
    }

    if (chosenPreset)
        plan.selectedPresetId = chosenPreset->id;

    // 3. Resolve Qt6 Kit (explicit > extra args > preset)
    auto findKitInSnapshot = [&snapshot](const QString &path) -> std::optional<QtKitInfo> {
        const QString normQt6 = normalizeQt6DirForCompare(path);
        for (const QtKitInfo &kit : snapshot.qtKits) {
            if (!kit.valid)
                continue;
            if (samePath(kit.rootDir, path) || samePath(kit.qt6Dir, path)
                || samePath(normalizeQt6DirForCompare(kit.qt6Dir), normQt6)) {
                return kit;
            }
        }
        return std::nullopt;
    };

    const bool hasExtraQtOverride = !extraQt6Dir.isEmpty() || !extraPrefixPath.isEmpty();
    if (!explicitSettings.qtPrefixPath.trimmed().isEmpty()) {
        if (auto fromSnap = findKitInSnapshot(explicitSettings.qtPrefixPath)) {
            plan.qtKit = *fromSnap;
        } else {
            QString kitErr;
            QtKitInfo inspected = inspectQtKit(explicitSettings.qtPrefixPath, &kitErr);
            if (!inspected.valid)
                return failPlan(BuildFailureCategory::MissingQt6,
                                kitErr.isEmpty()
                                    ? QCoreApplication::translate("BuildEnvironment", "Configured Qt6 kit path is invalid: %1").arg(explicitSettings.qtPrefixPath)
                                    : kitErr);
            inspected.source = QStringLiteral("explicit");
            plan.qtKit = inspected;
        }
    } else if (hasExtraQtOverride) {
        const QString qtPathCandidate = !extraQt6Dir.isEmpty() ? extraQt6Dir : extraPrefixPath;
        if (auto fromSnap = findKitInSnapshot(qtPathCandidate)) {
            plan.qtKit = *fromSnap;
        } else {
            QtKitInfo inspected = inspectQtKit(qtPathCandidate);
            if (inspected.valid)
                plan.qtKit = inspected;
            else
                plan.qt6Dir = normalizePath(qtPathCandidate);
        }
    } else if (chosenPreset && chosenPreset->qtKit.valid) {
        plan.qtKit = chosenPreset->qtKit;
    } else if (!snapshot.qtKits.isEmpty() && snapshot.qtKits.first().valid) {
        plan.qtKit = snapshot.qtKits.first();
    } else {
        return failPlan(BuildFailureCategory::MissingQt6,
                        QCoreApplication::translate("BuildEnvironment", "No valid Qt6 Widgets kit was found. Configure a Qt6 installation path."));
    }

    if (plan.qtKit) {
        plan.qt6Dir = plan.qtKit->qt6Dir;
        plan.abi = plan.qtKit->abi;
        plan.arch = plan.qtKit->arch;
    }

    // 4. Resolve generator, platform, and build configuration
    if (!extraGen.isEmpty())
        plan.generator = extraGen;
    else if (!explicitSettings.generator.trimmed().isEmpty())
        plan.generator = explicitSettings.generator.trimmed();
    else if (chosenPreset)
        plan.generator = chosenPreset->generatorName;

    if (plan.generator.isEmpty()) {
        return failPlan(BuildFailureCategory::MissingGenerator,
                        QCoreApplication::translate("BuildEnvironment", "No compatible CMake generator could be determined for the selected Qt6 kit."));
    }

    if (!snapshot.cmake.supportedGenerators.isEmpty()
        && !cmakeSupportsGenerator(snapshot.cmake, plan.generator)) {
        return failPlan(BuildFailureCategory::MissingGenerator,
                        QCoreApplication::translate("BuildEnvironment", "CMake at %1 does not support generator \"%2\".")
                            .arg(plan.cmakeExecutable, plan.generator));
    }

    plan.generatorKind = generatorKindFromName(plan.generator);
    plan.isMultiConfig = isMultiConfigGeneratorName(plan.generator);

    if (!extraPlatform.isEmpty())
        plan.generatorPlatform = extraPlatform;
    else if (!explicitSettings.generatorPlatform.trimmed().isEmpty())
        plan.generatorPlatform = explicitSettings.generatorPlatform.trimmed();
    else if (chosenPreset && chosenPreset->generatorName.compare(plan.generator, Qt::CaseInsensitive) == 0)
        plan.generatorPlatform = chosenPreset->generatorPlatform;
    else if (plan.generatorKind == GeneratorKind::VisualStudio && plan.arch != TargetArch::Unknown)
        plan.generatorPlatform = cmakePlatformForArch(plan.arch);

    if (!extraBuildType.isEmpty())
        plan.buildConfiguration = extraBuildType;
    else if (!explicitSettings.buildConfiguration.trimmed().isEmpty())
        plan.buildConfiguration = explicitSettings.buildConfiguration.trimmed();
    else if (chosenPreset && !chosenPreset->defaultBuildConfiguration.isEmpty())
        plan.buildConfiguration = chosenPreset->defaultBuildConfiguration;
    else
        plan.buildConfiguration = QStringLiteral("Release");

    if (!isValidBuildConfigurationName(plan.buildConfiguration)) {
        return failPlan(BuildFailureCategory::InvalidBuildConfiguration,
                        QCoreApplication::translate("BuildEnvironment", "Invalid build configuration name: \"%1\".").arg(plan.buildConfiguration));
    }

    // 5. Resolve companion tools (VS, vcvarsall, MinGW, Ninja, windeployqt)
    ToolchainAbi compilerAbiHint = ToolchainAbi::Unknown;
    TargetArch compilerArchHint = TargetArch::Unknown;

    if (!extraCxxCompiler.isEmpty()) {
        plan.cxxCompilerPath = normalizePath(extraCxxCompiler);
    }

    if (plan.generatorKind == GeneratorKind::VisualStudio) {
        if (plan.abi == ToolchainAbi::Unknown)
            plan.abi = ToolchainAbi::Msvc;
        if (!explicitSettings.vsInstallationPath.trimmed().isEmpty()) {
            plan.vsInstallationPath = normalizePath(explicitSettings.vsInstallationPath);
        } else if (chosenPreset && !chosenPreset->vsInstallationPath.isEmpty()) {
            plan.vsInstallationPath = chosenPreset->vsInstallationPath;
            plan.vcvarsallPath = chosenPreset->vcvarsallPath;
        } else {
            for (const VisualStudioInstallation &vs : snapshot.visualStudios) {
                if (vs.isValid && vs.matchedCMakeGenerator.compare(plan.generator, Qt::CaseInsensitive) == 0) {
                    plan.vsInstallationPath = vs.installationPath;
                    plan.vcvarsallPath = vs.vcvarsallPath;
                    break;
                }
            }
        }
    } else if (plan.generatorKind == GeneratorKind::Ninja) {
        if (!explicitSettings.ninjaExecutable.trimmed().isEmpty())
            plan.ninjaExecutable = normalizePath(explicitSettings.ninjaExecutable);
        else if (!extraMakeProgram.isEmpty())
            plan.ninjaExecutable = normalizePath(extraMakeProgram);
        else if (chosenPreset && !chosenPreset->ninjaPath.isEmpty())
            plan.ninjaExecutable = chosenPreset->ninjaPath;
        else if (snapshot.ninja.found)
            plan.ninjaExecutable = snapshot.ninja.executablePath;

        plan.makeProgramPath = plan.ninjaExecutable;
        if (plan.ninjaExecutable.isEmpty()) {
            return failPlan(BuildFailureCategory::MissingBuildTool,
                            QCoreApplication::translate("BuildEnvironment", "Ninja generator was selected, but no Ninja executable was found."));
        }

        const AbiValidationResult earlyNinjaAbi = validateAbiCompatibility(
            plan.generator, plan.generatorPlatform, plan.qtKit ? &(*plan.qtKit) : nullptr,
            plan.cxxCompilerPath, compilerAbiHint, compilerArchHint);
        if (!earlyNinjaAbi.compatible)
            return failPlan(earlyNinjaAbi.failureCategory, earlyNinjaAbi.error);

        const ToolchainAbi effectiveAbi = plan.abi != ToolchainAbi::Unknown
            ? plan.abi
            : inferAbiFromText(plan.cxxCompilerPath);
        if (effectiveAbi == ToolchainAbi::Msvc) {
            plan.requiresVcvarsCapture = true;
            if (explicitSettings.vsInstallationPath.trimmed().isEmpty()
                && chosenPreset && !chosenPreset->vcvarsallPath.isEmpty()) {
                plan.vsInstallationPath = chosenPreset->vsInstallationPath;
                plan.vcvarsallPath = chosenPreset->vcvarsallPath;
            } else {
                for (const VisualStudioInstallation &vs : snapshot.visualStudios) {
                    if (!vs.isValid || vs.vcvarsallPath.isEmpty())
                        continue;
                    if (!explicitSettings.vsInstallationPath.trimmed().isEmpty()
                        && !samePath(vs.installationPath, explicitSettings.vsInstallationPath)) {
                        continue;
                    }
                    if (plan.arch == TargetArch::Unknown || vs.availableArchitectures.isEmpty()
                        || vs.availableArchitectures.contains(plan.arch)) {
                        plan.vsInstallationPath = vs.installationPath;
                        plan.vcvarsallPath = vs.vcvarsallPath;
                        break;
                    }
                }
            }
            if (plan.vcvarsallPath.isEmpty() && !explicitSettings.vsInstallationPath.trimmed().isEmpty()) {
                const QString candidate = normalizePath(
                    explicitSettings.vsInstallationPath + QStringLiteral("/VC/Auxiliary/Build/vcvarsall.bat"));
                QString err;
                if (safeAbsolutePath(candidate, false, true, &err)) {
                    plan.vsInstallationPath = normalizePath(explicitSettings.vsInstallationPath);
                    plan.vcvarsallPath = candidate;
                }
            }
            if (plan.vcvarsallPath.isEmpty()) {
                return failPlan(BuildFailureCategory::MissingVcvars,
                                QCoreApplication::translate("BuildEnvironment", "MSVC + Ninja build requires Visual Studio vcvarsall.bat, which was not found."));
            }
        } else if (effectiveAbi == ToolchainAbi::MinGW) {
            std::optional<MinGWToolchainInfo> matchedMinGW;
            if (!explicitSettings.mingwBinDir.trimmed().isEmpty()) {
                for (const MinGWToolchainInfo &m : snapshot.mingwToolchains) {
                    if (samePath(m.binDir, explicitSettings.mingwBinDir)) {
                        matchedMinGW = m;
                        break;
                    }
                }
                if (!matchedMinGW) {
                    MinGWToolchainInfo probed = inspectMinGWBinDir(
                        explicitSettings.mingwBinDir, false, QStringLiteral("explicit"),
                        QProcessEnvironment::systemEnvironment());
                    if (probed.valid)
                        matchedMinGW = probed;
                }
            } else if (chosenPreset && !chosenPreset->mingwBinDir.isEmpty()) {
                for (const MinGWToolchainInfo &m : snapshot.mingwToolchains) {
                    if (samePath(m.binDir, chosenPreset->mingwBinDir)) {
                        matchedMinGW = m;
                        break;
                    }
                }
            }
            if (!matchedMinGW) {
                for (const MinGWToolchainInfo &m : snapshot.mingwToolchains) {
                    if (m.valid && (plan.arch == TargetArch::Unknown || m.arch == plan.arch)) {
                        matchedMinGW = m;
                        break;
                    }
                }
            }
            if (matchedMinGW) {
                plan.mingwBinDir = matchedMinGW->binDir;
                if (plan.cxxCompilerPath.isEmpty())
                    plan.cxxCompilerPath = matchedMinGW->gxxPath;
                compilerAbiHint = ToolchainAbi::MinGW;
                compilerArchHint = matchedMinGW->arch;
            } else if (plan.cxxCompilerPath.isEmpty()) {
                return failPlan(BuildFailureCategory::MissingCompiler,
                                QCoreApplication::translate("BuildEnvironment", "No matching MinGW C++ compiler (g++) was found for %1.")
                                    .arg(archDisplayName(plan.arch)));
            }
        }
    } else if (plan.generatorKind == GeneratorKind::MinGWMakefiles) {
        std::optional<MinGWToolchainInfo> matchedMinGW;
        if (!explicitSettings.mingwBinDir.trimmed().isEmpty()) {
            for (const MinGWToolchainInfo &m : snapshot.mingwToolchains) {
                if (samePath(m.binDir, explicitSettings.mingwBinDir)) {
                    matchedMinGW = m;
                    break;
                }
            }
            if (!matchedMinGW) {
                MinGWToolchainInfo probed = inspectMinGWBinDir(
                    explicitSettings.mingwBinDir, false, QStringLiteral("explicit"),
                    QProcessEnvironment::systemEnvironment());
                if (probed.valid)
                    matchedMinGW = probed;
            }
        } else if (chosenPreset && !chosenPreset->mingwBinDir.isEmpty()) {
            for (const MinGWToolchainInfo &m : snapshot.mingwToolchains) {
                if (samePath(m.binDir, chosenPreset->mingwBinDir)) {
                    matchedMinGW = m;
                    break;
                }
            }
        }
        if (!matchedMinGW) {
            for (const MinGWToolchainInfo &m : snapshot.mingwToolchains) {
                if (m.valid && (plan.arch == TargetArch::Unknown || m.arch == plan.arch)) {
                    matchedMinGW = m;
                    break;
                }
            }
        }
        if (matchedMinGW) {
            plan.mingwBinDir = matchedMinGW->binDir;
            if (plan.cxxCompilerPath.isEmpty())
                plan.cxxCompilerPath = matchedMinGW->gxxPath;
            plan.makeProgramPath = !extraMakeProgram.isEmpty() ? normalizePath(extraMakeProgram) : matchedMinGW->makePath;
            compilerAbiHint = ToolchainAbi::MinGW;
            compilerArchHint = matchedMinGW->arch;
        } else {
            plan.makeProgramPath = normalizePath(extraMakeProgram);
        }
        // Validate ABI BEFORE missing-compiler check so MSVC Qt + MinGW Makefiles reports AbiMismatch!
        const AbiValidationResult earlyAbi = validateAbiCompatibility(
            plan.generator, plan.generatorPlatform, plan.qtKit ? &(*plan.qtKit) : nullptr,
            plan.cxxCompilerPath, compilerAbiHint, compilerArchHint);
        if (!earlyAbi.compatible)
            return failPlan(earlyAbi.failureCategory, earlyAbi.error);

        if (plan.cxxCompilerPath.isEmpty()) {
            return failPlan(BuildFailureCategory::MissingCompiler,
                            QCoreApplication::translate("BuildEnvironment", "MinGW Makefiles generator requires g++, which was not found for %1.")
                                .arg(archDisplayName(plan.arch)));
        }
        if (plan.makeProgramPath.isEmpty()) {
            return failPlan(BuildFailureCategory::MissingBuildTool,
                            QCoreApplication::translate("BuildEnvironment", "MinGW Makefiles generator requires mingw32-make, which was not found."));
        }
    }

    // 6. Mandatory ABI & architecture compatibility check
    const AbiValidationResult abiResult = validateAbiCompatibility(
        plan.generator,
        plan.generatorPlatform,
        plan.qtKit ? &(*plan.qtKit) : nullptr,
        plan.cxxCompilerPath,
        compilerAbiHint,
        compilerArchHint);
    if (!abiResult.compatible)
        return failPlan(abiResult.failureCategory, abiResult.error);

    if (!explicitSettings.windeployqtExecutable.trimmed().isEmpty())
        plan.windeployqtExecutable = normalizePath(explicitSettings.windeployqtExecutable);
    else if (plan.qtKit)
        plan.windeployqtExecutable = plan.qtKit->windeployqtPath;

    // 7. Existing CMakeCache.txt conflict check (never auto-cleans!)
    if (!buildDirectory.trimmed().isEmpty()) {
        const CMakeCacheSummary cache = inspectCMakeCache(buildDirectory);
        plan.cacheConflict = detectCacheConflict(
            cache,
            sourceDirectory,
            plan.generator,
            plan.generatorPlatform,
            plan.abi,
            plan.arch,
            plan.qt6Dir,
            plan.buildConfiguration,
            buildDirectory);
        if (plan.cacheConflict.hasConflict) {
            QString msg = plan.cacheConflict.reasons.join(QLatin1Char(' '));
            if (!plan.cacheConflict.suggestedNewBuildDirectory.isEmpty()) {
                msg += QLatin1Char(' ')
                    + QCoreApplication::translate("BuildEnvironment", "Use a new build directory such as %1 instead of reusing the conflicting cache.")
                          .arg(plan.cacheConflict.suggestedNewBuildDirectory);
            }
            return failPlan(BuildFailureCategory::CacheConflict, msg);
        }
    }

    // 8. Assemble configureArguments without duplicating explicit user flags
    const QStringList &extraCfg = explicitSettings.extraConfigureArguments;
    if (!hasConfigureOption(extraCfg, QStringLiteral("-G"))) {
        plan.configureArguments.append(QStringLiteral("-G"));
        plan.configureArguments.append(plan.generator);
    }
    if (plan.generatorKind == GeneratorKind::VisualStudio
        && !plan.generatorPlatform.isEmpty()
        && !hasConfigureOption(extraCfg, QStringLiteral("-A"))) {
        plan.configureArguments.append(QStringLiteral("-A"));
        plan.configureArguments.append(plan.generatorPlatform);
    }
    if (plan.qtKit && !plan.qtKit->rootDir.isEmpty()
        && !hasCMakeDefine(extraCfg, QStringLiteral("CMAKE_PREFIX_PATH"))
        && !hasCMakeDefine(extraCfg, QStringLiteral("Qt6_DIR"))) {
        plan.configureArguments.append(QStringLiteral("-DCMAKE_PREFIX_PATH=%1").arg(plan.qtKit->rootDir));
    }
    if (!plan.isMultiConfig
        && !plan.buildConfiguration.isEmpty()
        && !hasCMakeDefine(extraCfg, QStringLiteral("CMAKE_BUILD_TYPE"))) {
        plan.configureArguments.append(QStringLiteral("-DCMAKE_BUILD_TYPE=%1").arg(plan.buildConfiguration));
    }
    if (!plan.makeProgramPath.isEmpty()
        && (plan.generatorKind == GeneratorKind::Ninja || plan.generatorKind == GeneratorKind::MinGWMakefiles)
        && !hasCMakeDefine(extraCfg, QStringLiteral("CMAKE_MAKE_PROGRAM"))) {
        plan.configureArguments.append(QStringLiteral("-DCMAKE_MAKE_PROGRAM=%1").arg(plan.makeProgramPath));
    }
    if (!plan.cxxCompilerPath.isEmpty()
        && plan.abi == ToolchainAbi::MinGW
        && !hasCMakeDefine(extraCfg, QStringLiteral("CMAKE_CXX_COMPILER"))) {
        plan.configureArguments.append(QStringLiteral("-DCMAKE_CXX_COMPILER=%1").arg(plan.cxxCompilerPath));
    }
    plan.configureArguments.append(extraCfg);

    // 9. Assemble buildArguments without duplicating --config / --target
    const QStringList &extraBuild = explicitSettings.extraBuildArguments;
    if (plan.isMultiConfig && !hasBuildOption(extraBuild, QStringLiteral("--config"))) {
        plan.buildArguments.append(QStringLiteral("--config"));
        plan.buildArguments.append(plan.buildConfiguration);
    }
    if (!hasBuildOption(extraBuild, QStringLiteral("--target"), QStringLiteral("-t"))) {
        plan.buildArguments.append(QStringLiteral("--target"));
        plan.buildArguments.append(QStringLiteral("generated_app"));
    }
    plan.buildArguments.append(extraBuild);

    plan.valid = true;
    return plan;
}

QProcessEnvironment parseCapturedEnvironmentOutput(const QByteArray &output)
{
    QProcessEnvironment env;
    const QList<QByteArray> lines = output.split('\n');
    for (QByteArray rawLine : lines) {
        if (rawLine.endsWith('\r'))
            rawLine.chop(1);
        if (rawLine.isEmpty() || rawLine.startsWith('='))
            continue;
        const int eqIndex = rawLine.indexOf('=');
        if (eqIndex <= 0)
            continue;
        const QString key = QString::fromLocal8Bit(rawLine.left(eqIndex));
        const QString value = QString::fromLocal8Bit(rawLine.mid(eqIndex + 1));
        if (!key.isEmpty())
            env.insert(key, value);
    }
    return AiCredentialStore::childEnvironment(env);
}

QProcessEnvironment captureMsvcEnvironment(
    const QString &vcvarsallPath,
    TargetArch arch,
    const QProcessEnvironment &baseEnv,
    QString *error,
    int timeoutMs)
{
    if (error)
        error->clear();

#ifndef Q_OS_WIN
    Q_UNUSED(vcvarsallPath);
    Q_UNUSED(arch);
    Q_UNUSED(baseEnv);
    Q_UNUSED(timeoutMs);
    fail(error, QCoreApplication::translate("BuildEnvironment", "Capturing Visual Studio vcvarsall.bat environment is only supported on Windows."));
    return {};
#else
    QString err;
    if (!safeAbsolutePath(vcvarsallPath, false, true, &err)) {
        fail(error, err);
        return {};
    }

    const QString archArg = vcvarsArchArgument(arch);
    if (archArg.isEmpty()) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Unsupported target architecture for vcvarsall.bat."));
        return {};
    }

    const QString nativeVcvars = QDir::toNativeSeparators(normalizePath(vcvarsallPath));
    static const QString forbiddenCmdChars = QStringLiteral("\"&|<>^%!\r\n");
    for (const QChar ch : nativeVcvars) {
        if (forbiddenCmdChars.contains(ch)) {
            fail(error, QCoreApplication::translate("BuildEnvironment", "vcvarsall.bat path contains unsafe shell characters: %1").arg(nativeVcvars));
            return {};
        }
    }

    const QProcessEnvironment cleanBase = AiCredentialStore::childEnvironment(baseEnv);
    QString comSpec = cleanBase.value(QStringLiteral("ComSpec"));
    if (comSpec.isEmpty())
        comSpec = QStandardPaths::findExecutable(QStringLiteral("cmd.exe"));
    if (comSpec.isEmpty())
        comSpec = QStringLiteral("cmd.exe");

    QProcess process;
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.setProcessEnvironment(cleanBase);
    process.setNativeArguments(
        QStringLiteral("/d /s /c \"\"%1\" %2 >nul && set\"").arg(nativeVcvars, archArg));
    process.start(comSpec);

    if (!process.waitForStarted(timeoutMs)) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Could not start cmd.exe to capture Visual Studio environment: %1").arg(process.errorString()));
        return {};
    }
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(2000);
        fail(error, QCoreApplication::translate("BuildEnvironment", "Timed out while capturing Visual Studio environment from %1.").arg(nativeVcvars));
        return {};
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        const QString stderrText = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
        fail(error, stderrText.isEmpty()
                        ? QCoreApplication::translate("BuildEnvironment", "vcvarsall.bat failed with exit code %1.").arg(process.exitCode())
                        : QCoreApplication::translate("BuildEnvironment", "vcvarsall.bat failed: %1").arg(stderrText));
        return {};
    }

    QProcessEnvironment captured = parseCapturedEnvironmentOutput(process.readAllStandardOutput());
    if (captured.isEmpty()) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "No environment variables were captured from vcvarsall.bat."));
        return {};
    }
    return captured;
#endif
}

QProcessEnvironment buildProcessEnvironmentForBuild(
    const ResolvedBuildPlan &plan,
    const QProcessEnvironment &baseEnv,
    QString *error)
{
    if (error)
        error->clear();

    QProcessEnvironment env = AiCredentialStore::childEnvironment(baseEnv);

    if (plan.generatorKind == GeneratorKind::VisualStudio)
        return env;

    if (plan.generatorKind == GeneratorKind::Ninja && plan.abi == ToolchainAbi::Msvc) {
        env = captureMsvcEnvironment(plan.vcvarsallPath, plan.arch, env, error);
        if (env.isEmpty())
            return {};
        if (!plan.ninjaExecutable.isEmpty()) {
            const QString ninjaDir = normalizePath(QFileInfo(plan.ninjaExecutable).absolutePath());
            QString err;
            if (safeAbsolutePath(ninjaDir, true, false, &err))
                prependToPathEnv(env, {ninjaDir});
        }
        return AiCredentialStore::childEnvironment(env);
    }

    if (plan.abi == ToolchainAbi::MinGW) {
        QStringList prefixes;
        if (!plan.mingwBinDir.isEmpty()) {
            QString err;
            if (!safeAbsolutePath(plan.mingwBinDir, true, false, &err)) {
                fail(error, err);
                return {};
            }
            prefixes.append(plan.mingwBinDir);
        }
        if (plan.generatorKind == GeneratorKind::Ninja && !plan.ninjaExecutable.isEmpty()) {
            const QString ninjaDir = normalizePath(QFileInfo(plan.ninjaExecutable).absolutePath());
            QString err;
            if (safeAbsolutePath(ninjaDir, true, false, &err))
                prefixes.append(ninjaDir);
        }
        prependToPathEnv(env, prefixes);
        return AiCredentialStore::childEnvironment(env);
    }

    return env;
}

std::optional<QtKitInfo> matchTrustedQtKit(
    const QString &qt6DirFromCache,
    const BuildEnvironmentSnapshot &detectedSnapshot,
    const QString &explicitQtPath,
    QString *error)
{
    if (error)
        error->clear();

    QString err;
    if (!safeAbsolutePath(qt6DirFromCache, true, false, &err)) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Cached Qt6_DIR failed safety validation: %1").arg(err));
        return std::nullopt;
    }

    QtKitInfo cachedKit = inspectQtKit(qt6DirFromCache, &err);
    if (!cachedKit.valid) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Cached Qt6_DIR is not a valid Qt6 Widgets kit: %1").arg(err));
        return std::nullopt;
    }
    if (cachedKit.abi == ToolchainAbi::Unknown || cachedKit.arch == TargetArch::Unknown) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Could not verify ABI and architecture for cached Qt6 kit at %1.").arg(cachedKit.rootDir));
        return std::nullopt;
    }
    if (cachedKit.binDir.isEmpty()) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Cached Qt6 kit at %1 does not have a valid bin directory.").arg(cachedKit.rootDir));
        return std::nullopt;
    }

    if (!explicitQtPath.trimmed().isEmpty()) {
        QtKitInfo explicitKit = inspectQtKit(explicitQtPath, &err);
        if (!explicitKit.valid) {
            fail(error, QCoreApplication::translate("BuildEnvironment", "Explicit Qt6 kit path is invalid: %1").arg(err));
            return std::nullopt;
        }
        if (!samePath(cachedKit.rootDir, explicitKit.rootDir)
            || cachedKit.abi != explicitKit.abi
            || cachedKit.arch != explicitKit.arch) {
            fail(error, QCoreApplication::translate("BuildEnvironment", "Cached Qt6_DIR (%1) does not match the configured Qt6 kit (%2).")
                            .arg(cachedKit.rootDir, explicitKit.rootDir));
            return std::nullopt;
        }
        return explicitKit;
    }

    for (const QtKitInfo &trusted : detectedSnapshot.qtKits) {
        if (!trusted.valid)
            continue;
        if (samePath(trusted.rootDir, cachedKit.rootDir)
            && samePath(trusted.qt6Dir, cachedKit.qt6Dir)) {
            if (trusted.abi != cachedKit.abi || trusted.arch != cachedKit.arch) {
                fail(error, QCoreApplication::translate("BuildEnvironment", "Cached Qt6 kit ABI/architecture does not match the detected Qt6 kit at %1.")
                                .arg(trusted.rootDir));
                return std::nullopt;
            }
            return trusted;
        }
    }

    // A cache can point anywhere. Only a kit the user configured or that was
    // discovered by environment detection may supply runtime DLLs and plugins.
    fail(error, QCoreApplication::translate("BuildEnvironment", "Cached Qt6_DIR (%1) does not match any configured or detected Qt6 kit.")
                    .arg(cachedKit.rootDir));
    return std::nullopt;
}

QProcessEnvironment buildRuntimeEnvironment(
    const QtKitInfo &qtKit,
    const QString &cxxCompilerPath,
    const QProcessEnvironment &baseEnv,
    QString *error,
    const QStringList &trustedMinGWBinDirs)
{
    if (error)
        error->clear();

    if (!qtKit.valid) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Qt6 kit is not valid."));
        return {};
    }

    QString err;
    if (!safeAbsolutePath(qtKit.binDir, true, false, &err)) {
        fail(error, QCoreApplication::translate("BuildEnvironment", "Qt6 bin directory failed safety validation: %1").arg(err));
        return {};
    }

    QStringList pathPrefixes = {qtKit.binDir};

    if (qtKit.abi == ToolchainAbi::MinGW && !cxxCompilerPath.trimmed().isEmpty()) {
        if (!safeAbsolutePath(cxxCompilerPath, false, true, &err)) {
            fail(error, QCoreApplication::translate("BuildEnvironment", "MinGW compiler path failed safety validation: %1").arg(err));
            return {};
        }
        TargetArch compilerArch = detectPeArchitecture(cxxCompilerPath);
        if (compilerArch == TargetArch::Unknown)
            compilerArch = archFromPlatformOrName(cxxCompilerPath);
        if (compilerArch != TargetArch::Unknown && qtKit.arch != TargetArch::Unknown
            && compilerArch != qtKit.arch) {
            fail(error, QCoreApplication::translate("BuildEnvironment", "MinGW runtime architecture (%1) does not match Qt6 kit architecture (%2).")
                            .arg(archDisplayName(compilerArch), archDisplayName(qtKit.arch)));
            return {};
        }
        const QString compilerBinDir = normalizePath(QFileInfo(cxxCompilerPath).absolutePath());
        if (!safeAbsolutePath(compilerBinDir, true, false, &err)) {
            fail(error, QCoreApplication::translate("BuildEnvironment", "MinGW runtime directory failed safety validation: %1").arg(err));
            return {};
        }
        // A cache can name any PE file as CMAKE_CXX_COMPILER. Only a directory
        // that matches the configured or detected MinGW toolchain may be put
        // on the development runtime PATH.
        bool trustedCompilerDir = false;
        for (const QString &trustedDir : trustedMinGWBinDirs) {
            if (samePath(trustedDir, compilerBinDir)) {
                trustedCompilerDir = true;
                break;
            }
        }
        if (!trustedCompilerDir) {
            fail(error, QCoreApplication::translate("BuildEnvironment", "Cached CMAKE_CXX_COMPILER directory (%1) does not match a configured or detected MinGW toolchain.")
                            .arg(compilerBinDir));
            return {};
        }
        pathPrefixes.append(compilerBinDir);
    }

    QProcessEnvironment env = AiCredentialStore::childEnvironment(baseEnv);
    prependToPathEnv(env, pathPrefixes);

    if (!qtKit.pluginsDir.isEmpty()) {
        if (safeAbsolutePath(qtKit.pluginsDir, true, false, &err))
            env.insert(QStringLiteral("QT_PLUGIN_PATH"), QDir::toNativeSeparators(normalizePath(qtKit.pluginsDir)));
    }

    return AiCredentialStore::childEnvironment(env);
}

BuildFailureCategory classifyBuildFailure(
    const BuildResult &result,
    const CMakeCacheSummary *cacheSummary,
    const QString &explicitGenerator)
{
    if (result.success)
        return BuildFailureCategory::None;

    const QString combined = result.error + QLatin1Char('\n')
        + result.standardError + QLatin1Char('\n')
        + result.standardOutput;
    const QString lower = combined.toLower();

    if (result.cmakeFailedToStart
        || lower.contains(QStringLiteral("could not start cmake"))
        || lower.contains(QStringLiteral("cmake executable must not be empty"))
        || lower.contains(QStringLiteral("cmake was not found"))) {
        return BuildFailureCategory::MissingCMake;
    }

    if (lower.contains(QStringLiteral("cmake 3.22 or higher is required"))
        || lower.contains(QStringLiteral("or higher is required.  you are running version"))
        || lower.contains(QStringLiteral("is too old; version"))
        || lower.contains(QStringLiteral("cmake_minimum_required"))) {
        return BuildFailureCategory::UnsupportedCMakeVersion;
    }

    if (lower.contains(QStringLiteral("does not match the generator used previously"))
        || (lower.contains(QStringLiteral("the source directory"))
            && lower.contains(QStringLiteral("does not match the source")))
        || (lower.contains(QStringLiteral("cmakecache.txt"))
            && (lower.contains(QStringLiteral("conflict")) || lower.contains(QStringLiteral("different"))))
        || (cacheSummary && cacheSummary->exists && !explicitGenerator.trimmed().isEmpty()
            && !cacheSummary->generator.isEmpty()
            && cacheSummary->generator.compare(explicitGenerator.trimmed(), Qt::CaseInsensitive) != 0)) {
        return BuildFailureCategory::CacheConflict;
    }

    if (lower.contains(QStringLiteral("abi mismatch"))
        || lower.contains(QStringLiteral("architecture mismatch"))
        || lower.contains(QStringLiteral("lnk4272"))
        || lower.contains(QStringLiteral("lnk1112"))
        || lower.contains(QStringLiteral("conflicts with target machine type"))
        || lower.contains(QStringLiteral("file format not recognized"))) {
        return BuildFailureCategory::AbiMismatch;
    }

    if (lower.contains(QStringLiteral("could not create named generator"))
        || lower.contains(QStringLiteral("could not find any instance of visual studio"))
        || lower.contains(QStringLiteral("does not support generator"))) {
        return BuildFailureCategory::MissingGenerator;
    }

    if (lower.contains(QStringLiteral("vcvarsall"))
        || lower.contains(QStringLiteral("visual studio environment"))) {
        return BuildFailureCategory::MissingVcvars;
    }

    if (lower.contains(QStringLiteral("cmake_make_program is not set"))
        || lower.contains(QStringLiteral("was not able to find a build program"))
        || lower.contains(QStringLiteral("no ninja executable was found"))
        || lower.contains(QStringLiteral("requires mingw32-make"))) {
        return BuildFailureCategory::MissingBuildTool;
    }

    if (lower.contains(QStringLiteral("no cmake_cxx_compiler could be found"))
        || lower.contains(QStringLiteral("cmake_cxx_compiler is not set"))
        || lower.contains(QStringLiteral("the cxx compiler identification is unknown"))
        || lower.contains(QStringLiteral("is not able to compile a simple test program"))
        || lower.contains(QStringLiteral("no matching mingw c++ compiler"))) {
        return BuildFailureCategory::MissingCompiler;
    }

    if (lower.contains(QStringLiteral("could not find a package configuration file provided by \"qt6\""))
        || lower.contains(QStringLiteral("could not find a package configuration file provided by \"qt6widgets\""))
        || lower.contains(QStringLiteral("findqt6.cmake"))
        || lower.contains(QStringLiteral("qt6_dir"))
        || lower.contains(QStringLiteral("no valid qt6 widgets kit"))) {
        return BuildFailureCategory::MissingQt6;
    }

    if (lower.contains(QStringLiteral("invalid build configuration")))
        return BuildFailureCategory::InvalidBuildConfiguration;

    if (lower.contains(QStringLiteral("multi-config"))
        || lower.contains(QStringLiteral("single-config build"))) {
        return BuildFailureCategory::UnsupportedMultiConfigLayout;
    }

    if (lower.contains(QStringLiteral("windeployqt")))
        return BuildFailureCategory::MissingWindeployqt;

    if (lower.contains(QStringLiteral("target directory is not empty"))
        || lower.contains(QStringLiteral("directory must be empty"))) {
        return BuildFailureCategory::DeployTargetNotEmpty;
    }

    if (lower.contains(QStringLiteral("0xc0000135"))
        || lower.contains(QStringLiteral("0xc0000139"))
        || lower.contains(QStringLiteral("0xc000007b"))
        || lower.contains(QStringLiteral("missing dll"))) {
        return BuildFailureCategory::RuntimeMissingDll;
    }

    static const QRegularExpression compileOrLinkRx(
        QStringLiteral(R"((\berror\s+c\d+\b|\blnk\d+\b|\bundefined reference\b|\bfatal error:|\berror:))"),
        QRegularExpression::CaseInsensitiveOption);
    if ((result.configureStarted && result.configureExitCode == 0
         && result.buildStarted && result.buildExitCode != 0)
        || compileOrLinkRx.match(combined).hasMatch()) {
        return BuildFailureCategory::CompileOrLinkError;
    }

    return BuildFailureCategory::Unknown;
}

ExplicitBuildSettings loadSavedSettings(const QSettings &settings)
{
    ExplicitBuildSettings values;
    values.cmakeExecutable = settings.value(KeyCMakeExecutable).toString().trimmed();
    values.generator = settings.value(KeyGenerator).toString().trimmed();
    values.generatorPlatform = settings.value(KeyGeneratorPlatform).toString().trimmed();
    values.buildConfiguration = settings.value(KeyBuildConfiguration).toString().trimmed();
    values.qtPrefixPath = settings.value(KeyQtPrefixPath).toString().trimmed();
    values.ninjaExecutable = settings.value(KeyNinjaExecutable).toString().trimmed();
    values.windeployqtExecutable = settings.value(KeyWindeployqtExecutable).toString().trimmed();
    values.mingwBinDir = settings.value(KeyMinGWBinDir).toString().trimmed();
    values.vsInstallationPath = settings.value(KeyVsInstallationPath).toString().trimmed();
    values.selectedPresetId = settings.value(KeySelectedPresetId).toString().trimmed();
    values.extraConfigureArguments = settings.value(KeyExtraConfigureArgs).toStringList();
    values.extraBuildArguments = settings.value(KeyExtraBuildArgs).toStringList();
    return values;
}

ExplicitBuildSettings loadSavedSettings()
{
    QSettings settings;
    return loadSavedSettings(settings);
}

void saveSettings(QSettings &settings, const ExplicitBuildSettings &values)
{
    auto setOrRemove = [&settings](const QString &key, const QString &value) {
        const QString trimmed = value.trimmed();
        if (trimmed.isEmpty())
            settings.remove(key);
        else
            settings.setValue(key, trimmed);
    };
    auto setOrRemoveList = [&settings](const QString &key, const QStringList &list) {
        if (list.isEmpty())
            settings.remove(key);
        else
            settings.setValue(key, list);
    };

    setOrRemove(KeyCMakeExecutable, values.cmakeExecutable);
    setOrRemove(KeyGenerator, values.generator);
    setOrRemove(KeyGeneratorPlatform, values.generatorPlatform);
    setOrRemove(KeyBuildConfiguration, values.buildConfiguration);
    setOrRemove(KeyQtPrefixPath, values.qtPrefixPath);
    setOrRemove(KeyNinjaExecutable, values.ninjaExecutable);
    setOrRemove(KeyWindeployqtExecutable, values.windeployqtExecutable);
    setOrRemove(KeyMinGWBinDir, values.mingwBinDir);
    setOrRemove(KeyVsInstallationPath, values.vsInstallationPath);
    setOrRemove(KeySelectedPresetId, values.selectedPresetId);
    setOrRemoveList(KeyExtraConfigureArgs, values.extraConfigureArguments);
    setOrRemoveList(KeyExtraBuildArgs, values.extraBuildArguments);
    settings.sync();
}

void saveSettings(const ExplicitBuildSettings &values)
{
    QSettings settings;
    saveSettings(settings, values);
}

void clearSavedSettings(QSettings &settings)
{
    settings.remove(QStringLiteral("buildEnvironment"));
    settings.sync();
}

} // namespace BuildEnvironment
