#pragma once

#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QVersionNumber>
#include <optional>

class QSettings;
struct BuildResult;

enum class ToolchainAbi
{
    Unknown,
    Msvc,
    MinGW
};

enum class TargetArch
{
    Unknown,
    X64,
    X86,
    Arm64
};

enum class GeneratorKind
{
    Unknown,
    VisualStudio,
    Ninja,
    MinGWMakefiles
};

enum class BuildFailureCategory
{
    None,
    MissingCMake,
    UnsupportedCMakeVersion,
    CacheConflict,
    AbiMismatch,
    MissingGenerator,
    MissingBuildTool,
    MissingQt6,
    MissingCompiler,
    MissingVcvars,
    InvalidBuildConfiguration,
    UnsupportedMultiConfigLayout,
    MissingWindeployqt,
    DeployTargetNotEmpty,
    RuntimeMissingDll,
    CompileOrLinkError,
    Unknown
};

enum class CacheConflictKind
{
    UnsafeCachePath,
    UnreadableCache,
    SourceDirectoryMismatch,
    GeneratorMismatch,
    PlatformMismatch,
    AbiMismatch,
    ArchMismatch,
    Qt6DirMismatch,
    BuildTypeMismatch
};

struct CMakeToolInfo
{
    bool found = false;
    bool supportedVersion = false;
    QString executablePath;
    QVersionNumber version;
    QString versionString;
    QStringList supportedGenerators;
    QString source;
    QString error;
};

struct VisualStudioInstallation
{
    QString instanceId;
    QString displayName;
    QString installationPath;
    QString installationVersion;
    int majorVersion = 0;
    QString vcvarsallPath;
    QString matchedCMakeGenerator;
    QString bundledNinjaPath;
    QList<TargetArch> availableArchitectures;
    bool hasVcTools = false;
    bool isValid = false;
};

struct QtKitInfo
{
    bool valid = false;
    QString rootDir;
    QString qt6Dir;
    QString binDir;
    QString pluginsDir;
    QString windeployqtPath;
    QVersionNumber version;
    QString versionString;
    ToolchainAbi abi = ToolchainAbi::Unknown;
    TargetArch arch = TargetArch::Unknown;
    QString displayName;
    QString source;
    QString error;
};

struct MinGWToolchainInfo
{
    bool valid = false;
    QString binDir;
    QString gxxPath;
    QString gccPath;
    QString makePath;
    TargetArch arch = TargetArch::Unknown;
    QVersionNumber version;
    QString versionString;
    bool fromQtTools = false;
    QString source;
    QString displayName;
};

struct NinjaToolInfo
{
    bool found = false;
    QString executablePath;
    QString versionString;
    QString source;
    QString error;
};

struct ToolchainPreset
{
    QString id;
    QString displayName;
    QString description;
    bool recommended = false;
    bool isMultiConfig = false;
    ToolchainAbi abi = ToolchainAbi::Unknown;
    TargetArch arch = TargetArch::Unknown;
    GeneratorKind generatorKind = GeneratorKind::Unknown;
    QString generatorName;
    QString generatorPlatform;
    QString defaultBuildConfiguration = QStringLiteral("Release");
    QtKitInfo qtKit;
    QString vsInstallationPath;
    QString vcvarsallPath;
    QString mingwBinDir;
    QString gxxPath;
    QString makePath;
    QString ninjaPath;
    bool requiresVcvarsCapture = false;
    bool hasWindeployqt = false;
};

struct ExplicitBuildSettings
{
    QString cmakeExecutable;
    QString generator;
    QString generatorPlatform;
    QString buildConfiguration;
    QString qtPrefixPath;
    QString ninjaExecutable;
    QString windeployqtExecutable;
    QString mingwBinDir;
    QString vsInstallationPath;
    QString selectedPresetId;
    QStringList extraConfigureArguments;
    QStringList extraBuildArguments;
};

struct DetectionOptions
{
    ExplicitBuildSettings explicitSettings;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    QString vswhereExecutable;
    QStringList additionalQtSearchRoots;
    QStringList additionalCMakeSearchPaths;
    QStringList additionalMinGWSearchPaths;
    QStringList additionalNinjaSearchPaths;
    bool scanStandardSystemLocations = true;
};

struct BuildEnvironmentSnapshot
{
    CMakeToolInfo cmake;
    QList<VisualStudioInstallation> visualStudios;
    QList<QtKitInfo> qtKits;
    QList<MinGWToolchainInfo> mingwToolchains;
    NinjaToolInfo ninja;
    QList<ToolchainPreset> presets;
    QStringList diagnostics;
};

struct CMakeCacheSummary
{
    bool exists = false;
    bool readable = false;
    bool unsafePath = false;
    QString cacheFilePath;
    QString error;
    QString sourceDirectory;
    QString projectName;
    QString generator;
    QString generatorPlatform;
    QStringList configurationTypes;
    QString buildType;
    QString qt6Dir;
    QString cxxCompiler;
    QString makeProgram;
    QString runtimeOutputDirectory;
    QString executableOutputPath;
    QString executableSuffix;
    QString executablePrefix;
    ToolchainAbi inferredAbi = ToolchainAbi::Unknown;
    TargetArch inferredArch = TargetArch::Unknown;

    bool isMultiConfig() const;
};

struct CacheConflictReport
{
    bool hasConflict = false;
    QList<CacheConflictKind> kinds;
    QStringList reasons;
    QString suggestedNewBuildDirectory;
};

struct AbiValidationResult
{
    bool compatible = true;
    BuildFailureCategory failureCategory = BuildFailureCategory::None;
    QString error;
};

struct ResolvedBuildPlan
{
    bool valid = false;
    BuildFailureCategory failureCategory = BuildFailureCategory::None;
    QString error;
    QStringList warnings;

    QString cmakeExecutable;
    QString generator;
    GeneratorKind generatorKind = GeneratorKind::Unknown;
    QString generatorPlatform;
    bool isMultiConfig = false;
    QString buildConfiguration;

    ToolchainAbi abi = ToolchainAbi::Unknown;
    TargetArch arch = TargetArch::Unknown;

    std::optional<QtKitInfo> qtKit;
    QString qt6Dir;
    QString vsInstallationPath;
    QString vcvarsallPath;
    QString mingwBinDir;
    QString cxxCompilerPath;
    QString makeProgramPath;
    QString ninjaExecutable;
    QString windeployqtExecutable;
    bool requiresVcvarsCapture = false;

    QStringList configureArguments;
    QStringList buildArguments;
    QString selectedPresetId;

    CacheConflictReport cacheConflict;
};

namespace BuildEnvironment {

inline constexpr int MinimumCMakeMajor = 3;
inline constexpr int MinimumCMakeMinor = 22;

// Display and classification helpers
QString abiDisplayName(ToolchainAbi abi);
QString archDisplayName(TargetArch arch);
QString cmakePlatformForArch(TargetArch arch);
QString vcvarsArchArgument(TargetArch arch);
TargetArch archFromPlatformOrName(const QString &text);
GeneratorKind generatorKindFromName(const QString &generatorName);
bool isMultiConfigGeneratorName(const QString &generatorName);
QString failureCategoryName(BuildFailureCategory category);

// Pure parsers for offline testing
QVersionNumber parseCMakeVersionOutput(const QString &output);
QStringList parseCMakeHelpGenerators(const QString &output);
QList<VisualStudioInstallation> parseVsWhereJson(
    const QByteArray &json,
    const QStringList &supportedGenerators);
CMakeCacheSummary parseCMakeCacheContent(const QByteArray &content);
QProcessEnvironment parseCapturedEnvironmentOutput(const QByteArray &output);

// Binary and Qt kit inspection
TargetArch detectPeArchitecture(const QString &filePath, QString *error = nullptr);
QtKitInfo inspectQtKit(const QString &path, QString *error = nullptr);
MinGWToolchainInfo inspectMinGWBinDirectory(const QString &binDir);

// Offline local environment detection (never downloads, installs, or mutates system env)
BuildEnvironmentSnapshot detect(const DetectionOptions &options = {});
QList<ToolchainPreset> buildPresets(const BuildEnvironmentSnapshot &snapshot);

// CMakeCache inspection and conflict detection (never deletes or cleans directories)
CMakeCacheSummary inspectCMakeCache(const QString &buildDirectory);
QString suggestNewBuildDirectory(const QString &buildDirectory, const QString &suffixHint = {});
CacheConflictReport detectCacheConflict(
    const CMakeCacheSummary &cache,
    const QString &targetSourceDir,
    const QString &targetGenerator,
    const QString &targetPlatform,
    ToolchainAbi targetAbi,
    TargetArch targetArch,
    const QString &targetQt6Dir,
    const QString &targetBuildType,
    const QString &buildDirectory = {});

// Inspect the final manual configure arguments without probing a toolchain.
CacheConflictReport detectManualCacheConflict(
    const QString &sourceDirectory,
    const QString &buildDirectory,
    const QStringList &configureArguments);

// ABI validation and build plan resolution
AbiValidationResult validateAbiCompatibility(
    const QString &generator,
    const QString &generatorPlatform,
    const QtKitInfo *qtKit,
    const QString &cxxCompilerPath = {},
    ToolchainAbi compilerAbiHint = ToolchainAbi::Unknown,
    TargetArch compilerArchHint = TargetArch::Unknown);

ResolvedBuildPlan resolveBuildPlan(
    const QString &sourceDirectory,
    const QString &buildDirectory,
    const ExplicitBuildSettings &explicitSettings,
    const BuildEnvironmentSnapshot &snapshot);

// Process-level environment builders (credentials stripped; never mutates system env)
QProcessEnvironment captureMsvcEnvironment(
    const QString &vcvarsallPath,
    TargetArch arch,
    const QProcessEnvironment &baseEnv = QProcessEnvironment::systemEnvironment(),
    QString *error = nullptr,
    int timeoutMs = 15000);

QProcessEnvironment buildProcessEnvironmentForBuild(
    const ResolvedBuildPlan &plan,
    const QProcessEnvironment &baseEnv = QProcessEnvironment::systemEnvironment(),
    QString *error = nullptr);

// Trusted Qt6 kit matching and process-level development runtime environment
std::optional<QtKitInfo> matchTrustedQtKit(
    const QString &qt6DirFromCache,
    const BuildEnvironmentSnapshot &detectedSnapshot,
    const QString &explicitQtPath = {},
    QString *error = nullptr);

QProcessEnvironment buildRuntimeEnvironment(
    const QtKitInfo &qtKit,
    const QString &cxxCompilerPath = {},
    const QProcessEnvironment &baseEnv = QProcessEnvironment::systemEnvironment(),
    QString *error = nullptr,
    const QStringList &trustedMinGWBinDirs = {});

// Build failure classification
BuildFailureCategory classifyBuildFailure(
    const BuildResult &result,
    const CMakeCacheSummary *cacheSummary = nullptr,
    const QString &explicitGenerator = {});

// Lightweight QSettings persistence (never stores or reads AI credentials)
ExplicitBuildSettings loadSavedSettings();
ExplicitBuildSettings loadSavedSettings(const QSettings &settings);
void saveSettings(const ExplicitBuildSettings &settings);
void saveSettings(QSettings &settings, const ExplicitBuildSettings &values);
void clearSavedSettings(QSettings &settings);

} // namespace BuildEnvironment
