#include "workspace/build_environment.h"
#include "workspace/build_service.h"
#include "app/main_window.h"

#include <QApplication>
#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

namespace {
bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QtKitInfo fakeKit(const QString &root, ToolchainAbi abi, TargetArch arch)
{
    QtKitInfo kit;
    kit.valid = true;
    kit.rootDir = root;
    kit.qt6Dir = root + QStringLiteral("/lib/cmake/Qt6");
    kit.binDir = root + QStringLiteral("/bin");
    kit.pluginsDir = root + QStringLiteral("/plugins");
    kit.abi = abi;
    kit.arch = arch;
    kit.version = QVersionNumber(6, 9, 3);
    kit.versionString = QStringLiteral("6.9.3");
    return kit;
}

BuildEnvironmentSnapshot planSnapshot()
{
    BuildEnvironmentSnapshot snapshot;
    snapshot.cmake.found = true;
    snapshot.cmake.supportedVersion = true;
    snapshot.cmake.executablePath = QStringLiteral("C:/Tools/CMake/bin/cmake.exe");
    snapshot.cmake.version = QVersionNumber(3, 30, 5);
    snapshot.cmake.versionString = QStringLiteral("3.30.5");
    snapshot.cmake.supportedGenerators = {QStringLiteral("Ninja"), QStringLiteral("MinGW Makefiles"),
                                         QStringLiteral("Visual Studio 17 2022")};

    QtKitInfo mingwKit = fakeKit(QStringLiteral("C:/Qt/6.9.3/mingw_64"), ToolchainAbi::MinGW, TargetArch::X64);
    QtKitInfo msvcKit = fakeKit(QStringLiteral("C:/Qt/6.9.3/msvc2022_64"), ToolchainAbi::Msvc, TargetArch::X64);
    snapshot.qtKits = {mingwKit, msvcKit};

    MinGWToolchainInfo mingw;
    mingw.valid = true;
    mingw.binDir = QStringLiteral("C:/Qt/Tools/mingw1310_64/bin");
    mingw.gxxPath = mingw.binDir + QStringLiteral("/g++.exe");
    mingw.makePath = mingw.binDir + QStringLiteral("/mingw32-make.exe");
    mingw.arch = TargetArch::X64;
    mingw.fromQtTools = true;
    snapshot.mingwToolchains = {mingw};

    snapshot.ninja.found = true;
    snapshot.ninja.executablePath = QStringLiteral("C:/Qt/Tools/Ninja/ninja.exe");

    VisualStudioInstallation vs;
    vs.isValid = true;
    vs.hasVcTools = true;
    vs.majorVersion = 17;
    vs.installationPath = QStringLiteral("C:/Program Files/Microsoft Visual Studio/2022/Community");
    vs.vcvarsallPath = vs.installationPath + QStringLiteral("/VC/Auxiliary/Build/vcvarsall.bat");
    vs.matchedCMakeGenerator = QStringLiteral("Visual Studio 17 2022");
    vs.availableArchitectures = {TargetArch::X64};
    snapshot.visualStudios = {vs};
    snapshot.presets = BuildEnvironment::buildPresets(snapshot);
    return snapshot;
}
}

class BuildEnvironmentTest final : public QObject
{
    Q_OBJECT
private slots:
    void parserOutputs()
    {
        QCOMPARE(BuildEnvironment::parseCMakeVersionOutput("cmake version 3.30.5\n"), QVersionNumber(3, 30, 5));
        QVERIFY(BuildEnvironment::parseCMakeVersionOutput("not a version").isNull());
        const QString help = QStringLiteral(
            "Generators\n\n"
            "The following generators are available on this platform (* marks default):\n"
            "  Visual Studio 17 2022        = Generates Visual Studio 2022 project files.\n"
            "                                 Use -A option to specify architecture.\n"
            "  Visual Studio 15 2017 [arch] = Generates Visual Studio 2017 project files.\n"
            "  MinGW Makefiles              = Generates a make file for use with mingw32-make.\n"
            "  Ninja                        = Generates build.ninja files.\n"
            "  CodeBlocks - NMake Makefiles JOM\n"
            "                               = Generates CodeBlocks project files.\n");
        const QStringList generators = BuildEnvironment::parseCMakeHelpGenerators(help);
        QVERIFY(generators.contains("Visual Studio 17 2022"));
        QVERIFY(generators.contains("Visual Studio 15 2017"));
        QVERIFY(generators.contains("MinGW Makefiles"));
        QVERIFY(generators.contains("Ninja"));
        QVERIFY(generators.contains("CodeBlocks - NMake Makefiles JOM"));
        QVERIFY(!generators.contains("The following generators are available on this platform (* marks default):"));

        const QByteArray json = QJsonDocument(QJsonArray{QJsonObject{
            {"instanceId", "abc"}, {"displayName", "VS 2022"}, {"installationPath", "C:/VS/2022"},
            {"installationVersion", "17.9.1"}}}).toJson();
        const auto vs = BuildEnvironment::parseVsWhereJson(json, {"Visual Studio 17 2022"});
        QCOMPARE(vs.size(), 1);
        QCOMPARE(vs.first().majorVersion, 17);
        QCOMPARE(vs.first().matchedCMakeGenerator, QStringLiteral("Visual Studio 17 2022"));
        QVERIFY(BuildEnvironment::parseVsWhereJson("not json", {}).isEmpty());
    }

    void peArchitectureFromHeader()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto makePe = [&temp](const QString &name, quint16 machine) {
            QByteArray bytes(0x60, '\0');
            bytes[0] = 'M'; bytes[1] = 'Z';
            const quint32 peOffset = 0x40;
            bytes[0x3C] = char(peOffset);
            bytes[peOffset] = 'P'; bytes[peOffset + 1] = 'E';
            bytes[peOffset + 4] = char(machine & 0xff);
            bytes[peOffset + 5] = char((machine >> 8) & 0xff);
            const QString path = temp.filePath(name);
            return writeBytes(path, bytes) ? path : QString();
        };
        const QString x64 = makePe("x64.exe", 0x8664);
        const QString x86 = makePe("x86.exe", 0x014c);
        QVERIFY(!x64.isEmpty() && !x86.isEmpty());
        QCOMPARE(BuildEnvironment::detectPeArchitecture(x64), TargetArch::X64);
        QCOMPARE(BuildEnvironment::detectPeArchitecture(x86), TargetArch::X86);
        const QString script = temp.filePath("script.exe");
        QVERIFY(writeBytes(script, "#!/bin/sh\n"));
        QCOMPARE(BuildEnvironment::detectPeArchitecture(script), TargetArch::Unknown);
    }

    void cacheParsingAndConflictDetection()
    {
        const QByteArray cacheBytes =
            "CMAKE_HOME_DIRECTORY:INTERNAL=C:/work/ws/generated-project\n"
            "CMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\n"
            "CMAKE_GENERATOR:INTERNAL=Visual Studio 17 2022\n"
            "CMAKE_GENERATOR_PLATFORM:INTERNAL=x64\n"
            "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release\n"
            "Qt6_DIR:PATH=C:/Qt/6.9.3/msvc2022_64/lib/cmake/Qt6\n"
            "CMAKE_CXX_COMPILER:FILEPATH=C:/VS/2022/VC/Tools/MSVC/14.38/bin/Hostx64/x64/cl.exe\n";
        const CMakeCacheSummary cache = BuildEnvironment::parseCMakeCacheContent(cacheBytes);
        QVERIFY(cache.isMultiConfig());
        QCOMPARE(cache.sourceDirectory, QStringLiteral("C:/work/ws/generated-project"));
        QCOMPARE(cache.generator, QStringLiteral("Visual Studio 17 2022"));
        QCOMPARE(cache.configurationTypes, QStringList({"Debug", "Release"}));
        QCOMPARE(cache.inferredAbi, ToolchainAbi::Msvc);
        QCOMPARE(cache.inferredArch, TargetArch::X64);

        QVERIFY(!BuildEnvironment::detectCacheConflict(cache, "C:/work/ws/generated-project",
            "Visual Studio 17 2022", "x64", ToolchainAbi::Msvc, TargetArch::X64,
            "C:/Qt/6.9.3/msvc2022_64", "Release", "C:/work/ws/build").hasConflict);

        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        const QString buildDir = parent.filePath("build");
        QVERIFY(QDir().mkpath(buildDir));
        const CacheConflictReport conflict = BuildEnvironment::detectCacheConflict(
            cache, "C:/work/other/generated-project", "MinGW Makefiles", "Win32",
            ToolchainAbi::MinGW, TargetArch::X86, "C:/Qt/6.9.3/mingw_64", "Debug", buildDir);
        QVERIFY(conflict.hasConflict);
        QVERIFY(conflict.kinds.contains(CacheConflictKind::SourceDirectoryMismatch));
        QVERIFY(conflict.kinds.contains(CacheConflictKind::GeneratorMismatch));
        QVERIFY(conflict.kinds.contains(CacheConflictKind::AbiMismatch));
        QVERIFY(conflict.kinds.contains(CacheConflictKind::ArchMismatch));
        QVERIFY(conflict.kinds.contains(CacheConflictKind::Qt6DirMismatch));
        QVERIFY(!conflict.suggestedNewBuildDirectory.isEmpty());
        QVERIFY(!QFileInfo::exists(conflict.suggestedNewBuildDirectory));
        bool rejected = false;
        Q_UNUSED(rejected);

        QVERIFY(writeBytes(buildDir + "/CMakeCache.txt", cacheBytes));
        const CMakeCacheSummary inspected = BuildEnvironment::inspectCMakeCache(buildDir);
        QVERIFY(inspected.exists && inspected.readable && !inspected.unsafePath);
        QCOMPARE(inspected.generator, QStringLiteral("Visual Studio 17 2022"));
    }

    void manualCacheUsesExplicitFinalConfigureArguments()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto source = temp.filePath("generated project");
        const auto build = temp.filePath("build");
        const auto cache = build + "/CMakeCache.txt";
        const auto kit = temp.filePath("Qt A/lib/cmake/Qt6");
        const auto otherKit = temp.filePath("Qt B/lib/cmake/Qt6");
        const auto check = [&](const QStringList &args) {
            return BuildEnvironment::detectManualCacheConflict(source, build, args);
        };
        QVERIFY(!check({"-GNinja"}).hasConflict);
        QVERIFY(!QFileInfo::exists(build));
        QVERIFY(QDir().mkpath(build));
        const QByteArray original = "CMAKE_HOME_DIRECTORY:INTERNAL=" + source.toUtf8()
            + "\nCMAKE_GENERATOR:INTERNAL=Ninja\nCMAKE_BUILD_TYPE:STRING=Debug\nQt6_DIR:PATH="
            + kit.toUtf8() + '\n';
        QVERIFY(writeBytes(cache, original));

        QVERIFY(!check({}).hasConflict);
        QVERIFY(!check({"-G", "Ninja", "-D", "CMAKE_BUILD_TYPE:STRING=Debug", "-DQt6_DIR=" + kit}).hasConflict);
        const auto type = check({"-GNinja", "-D", "CMAKE_BUILD_TYPE:STRING=Release"});
        QVERIFY(type.kinds.contains(CacheConflictKind::BuildTypeMismatch));
        QVERIFY(!type.suggestedNewBuildDirectory.isEmpty());
        QVERIFY(!QFileInfo::exists(type.suggestedNewBuildDirectory));
        QVERIFY(check({"-GMinGW Makefiles"}).kinds.contains(CacheConflictKind::GeneratorMismatch));
        QVERIFY(check({"-DQt6_DIR:PATH=" + otherKit}).kinds.contains(CacheConflictKind::Qt6DirMismatch));
        QVERIFY(BuildEnvironment::detectManualCacheConflict(temp.filePath("another"), build, {})
                    .kinds.contains(CacheConflictKind::SourceDirectoryMismatch));

        // A search prefix, a relative package hint and a cleared definition do
        // not establish that a different Qt installation has been selected.
        QVERIFY(!check({"-DCMAKE_PREFIX_PATH=" + otherKit}).hasConflict);
        QVERIFY(!check({"-D", "CMAKE_PREFIX_PATH:STRING=" + otherKit + ";" + kit}).hasConflict);
        QVERIFY(!check({"-DQt6_DIR=relative", "-DNOT_CMAKE_BUILD_TYPE=Release"}).hasConflict);
        QVERIFY(!check({"-DQt6_DIR=" + otherKit, "-U", "Qt6_*"}).hasConflict);
        QVERIFY(!check({"-DCMAKE_BUILD_TYPE=Release", "-D", "CMAKE_BUILD_TYPE=Debug",
                        "-DQt6_DIR=" + otherKit, "-DQt6_DIR:PATH=" + kit}).hasConflict);
        QVERIFY(check({"-DCMAKE_BUILD_TYPE=Debug", "-DCMAKE_BUILD_TYPE=Release"})
                    .kinds.contains(CacheConflictKind::BuildTypeMismatch));

        QFile file(cache);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), original);
    }

    void manualCacheSeparatesGeneratorPlatformFromMultiConfigSelection()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto source = temp.filePath("generated-project");
        const auto build = temp.filePath("build");
        QVERIFY(QDir().mkpath(build));
        QVERIFY(writeBytes(build + "/CMakeCache.txt",
            "CMAKE_GENERATOR:INTERNAL=Visual Studio 17 2022\n"
            "CMAKE_GENERATOR_PLATFORM:INTERNAL=x64\n"
            "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release\n"
            "CMAKE_BUILD_TYPE:STRING=Debug\n"));
        const auto check = [&](const QStringList &args) {
            return BuildEnvironment::detectManualCacheConflict(source, build, args);
        };
        QVERIFY(!check({"-G", "Visual Studio 17 2022", "-A", "x64", "-DCMAKE_BUILD_TYPE=Release"}).hasConflict);
        QVERIFY(!check({"-DCMAKE_BUILD_TYPE:STRING=Release"}).hasConflict);
        const auto conflict = check({"-AWin32", "-DCMAKE_BUILD_TYPE=Release"});
        QVERIFY(conflict.kinds.contains(CacheConflictKind::PlatformMismatch));
        QVERIFY(!conflict.kinds.contains(CacheConflictKind::BuildTypeMismatch));
        QVERIFY(check({"-A", "ARM64"}).kinds.contains(CacheConflictKind::PlatformMismatch));
    }

    void abiValidationRejectsMixedToolchains()
    {
        QtKitInfo mingw = fakeKit("C:/Qt/6.9.3/mingw_64", ToolchainAbi::MinGW, TargetArch::X64);
        QtKitInfo msvc = fakeKit("C:/Qt/6.9.3/msvc2022_64", ToolchainAbi::Msvc, TargetArch::X64);
        QVERIFY(BuildEnvironment::validateAbiCompatibility("MinGW Makefiles", {}, &mingw, {}, ToolchainAbi::MinGW, TargetArch::X64).compatible);
        QVERIFY(BuildEnvironment::validateAbiCompatibility("Ninja", {}, &mingw, {}, ToolchainAbi::MinGW, TargetArch::X64).compatible);
        const auto mixed = BuildEnvironment::validateAbiCompatibility("MinGW Makefiles", {}, &msvc, {}, ToolchainAbi::MinGW, TargetArch::X64);
        QVERIFY(!mixed.compatible);
        QCOMPARE(mixed.failureCategory, BuildFailureCategory::AbiMismatch);
        const auto wrongArch = BuildEnvironment::validateAbiCompatibility("Ninja", "Win32", &mingw);
        QVERIFY(!wrongArch.compatible);
        QCOMPARE(wrongArch.failureCategory, BuildFailureCategory::AbiMismatch);
    }

    void resolvePlansForNinjaMakefilesAndVisualStudio()
    {
        const BuildEnvironmentSnapshot snapshot = planSnapshot();
        QVERIFY(!snapshot.presets.isEmpty());
        QVERIFY(snapshot.presets.first().recommended);

        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString build = temp.filePath("build");
        const QString source = temp.filePath("workspace/generated-project");

        ExplicitBuildSettings ninja;
        ninja.cmakeExecutable = snapshot.cmake.executablePath;
        ninja.generator = QStringLiteral("Ninja");
        ninja.buildConfiguration = QStringLiteral("Release");
        ninja.qtPrefixPath = QStringLiteral("C:/Qt/6.9.3/mingw_64");
        ninja.ninjaExecutable = snapshot.ninja.executablePath;
        ninja.mingwBinDir = snapshot.mingwToolchains.first().binDir;
        const ResolvedBuildPlan ninjaPlan = BuildEnvironment::resolveBuildPlan(source, build, ninja, snapshot);
        QVERIFY2(ninjaPlan.valid, qPrintable(ninjaPlan.error));
        QCOMPARE(ninjaPlan.generator, QStringLiteral("Ninja"));
        QCOMPARE(ninjaPlan.abi, ToolchainAbi::MinGW);
        QVERIFY(ninjaPlan.configureArguments.contains("Ninja"));
        QVERIFY(ninjaPlan.configureArguments.contains("-DCMAKE_CXX_COMPILER=C:/Qt/Tools/mingw1310_64/bin/g++.exe"));
        QVERIFY(ninjaPlan.buildArguments.contains("--target"));
        QVERIFY(ninjaPlan.buildArguments.contains("generated_app"));
        QVERIFY(!ninjaPlan.isMultiConfig);

        ExplicitBuildSettings makefiles = ninja;
        makefiles.generator = QStringLiteral("MinGW Makefiles");
        makefiles.ninjaExecutable.clear();
        const ResolvedBuildPlan makePlan = BuildEnvironment::resolveBuildPlan(source, build, makefiles, snapshot);
        QVERIFY2(makePlan.valid, qPrintable(makePlan.error));
        QVERIFY(makePlan.configureArguments.contains("-DCMAKE_MAKE_PROGRAM=C:/Qt/Tools/mingw1310_64/bin/mingw32-make.exe"));

        ExplicitBuildSettings vs;
        vs.cmakeExecutable = snapshot.cmake.executablePath;
        vs.generator = QStringLiteral("Visual Studio 17 2022");
        vs.buildConfiguration = QStringLiteral("Debug");
        vs.qtPrefixPath = QStringLiteral("C:/Qt/6.9.3/msvc2022_64");
        vs.vsInstallationPath = snapshot.visualStudios.first().installationPath;
        const ResolvedBuildPlan vsPlan = BuildEnvironment::resolveBuildPlan(source, build, vs, snapshot);
        QVERIFY2(vsPlan.valid, qPrintable(vsPlan.error));
        QVERIFY(vsPlan.isMultiConfig);
        QCOMPARE(vsPlan.generatorPlatform, QStringLiteral("x64"));
        QVERIFY(vsPlan.configureArguments.contains("-A"));
        QVERIFY(vsPlan.configureArguments.contains("x64"));
        QVERIFY(vsPlan.buildArguments.contains("--config"));
        QVERIFY(vsPlan.buildArguments.contains("Debug"));
        QVERIFY(!vsPlan.configureArguments.contains("-DCMAKE_BUILD_TYPE=Debug"));

        // An explicit installation wins even when the UI still holds an older preset id.
        auto updated = snapshot;
        auto alternate = snapshot.visualStudios.first();
        alternate.installationPath = QStringLiteral("C:/VS/Alternate");
        alternate.vcvarsallPath = alternate.installationPath + QStringLiteral("/VC/Auxiliary/Build/vcvarsall.bat");
        updated.visualStudios.append(alternate);
        auto explicitNinja = vs;
        explicitNinja.generator = QStringLiteral("Ninja");
        explicitNinja.vsInstallationPath = alternate.installationPath;
        for (const auto &preset : snapshot.presets) {
            if (preset.generatorKind == GeneratorKind::Ninja && preset.abi == ToolchainAbi::Msvc)
                explicitNinja.selectedPresetId = preset.id;
        }
        QVERIFY(!explicitNinja.selectedPresetId.isEmpty());
        const auto explicitPlan = BuildEnvironment::resolveBuildPlan(source, build, explicitNinja, updated);
        QVERIFY2(explicitPlan.valid, qPrintable(explicitPlan.error));
        QCOMPARE(explicitPlan.vcvarsallPath, alternate.vcvarsallPath);

        ExplicitBuildSettings mixed = ninja;
        mixed.generator = QStringLiteral("Visual Studio 17 2022");
        const ResolvedBuildPlan mixedPlan = BuildEnvironment::resolveBuildPlan(source, build, mixed, snapshot);
        QVERIFY(!mixedPlan.valid);
        QCOMPARE(mixedPlan.failureCategory, BuildFailureCategory::AbiMismatch);

        QTemporaryDir cacheParent;
        QVERIFY(cacheParent.isValid());
        const QString conflicting = cacheParent.filePath("build");
        QVERIFY(QDir().mkpath(conflicting));
        QVERIFY(writeBytes(conflicting + "/CMakeCache.txt",
            "CMAKE_HOME_DIRECTORY:INTERNAL=C:/other/generated-project\nCMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\nCMAKE_GENERATOR:INTERNAL=Ninja\n"));
        const ResolvedBuildPlan conflict = BuildEnvironment::resolveBuildPlan(source, conflicting, ninja, snapshot);
        QVERIFY(!conflict.valid);
        QCOMPARE(conflict.failureCategory, BuildFailureCategory::CacheConflict);
        QVERIFY(!conflict.cacheConflict.suggestedNewBuildDirectory.isEmpty());
    }

    void trustedKitAndRuntimeEnvironment()
    {
        const QString qtDir = QStringLiteral(BLUEPRINT_TEST_QT6_DIR);
        const QString kitRoot = QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT);
        QString error;
        const QtKitInfo realKit = BuildEnvironment::inspectQtKit(kitRoot, &error);
        QVERIFY2(realKit.valid, qPrintable(error));
        QVERIFY(realKit.abi != ToolchainAbi::Unknown);
        QVERIFY(realKit.arch != TargetArch::Unknown);
        QVERIFY(!realKit.binDir.isEmpty() && !realKit.pluginsDir.isEmpty());

        BuildEnvironmentSnapshot snapshot;
        QtKitInfo detected = realKit;
        detected.source = QStringLiteral("detected");
        snapshot.qtKits = {detected};
        const auto matched = BuildEnvironment::matchTrustedQtKit(qtDir, snapshot, {}, &error);
        QVERIFY2(matched.has_value(), qPrintable(error));
        QCOMPARE(matched->rootDir, realKit.rootDir);
        QVERIFY(BuildEnvironment::matchTrustedQtKit(qtDir, BuildEnvironmentSnapshot{}, {}, &error) == std::nullopt);
        QVERIFY(!error.isEmpty());
        QVERIFY(BuildEnvironment::matchTrustedQtKit(qtDir, {}, kitRoot, &error).has_value());
        QtKitInfo other = fakeKit(QStringLiteral("C:/Qt/6.9.3/other_64"), ToolchainAbi::Msvc, TargetArch::X64);
        snapshot.qtKits = {other};
        QVERIFY(BuildEnvironment::matchTrustedQtKit(qtDir, snapshot, {}, &error) == std::nullopt);

        QProcessEnvironment base = QProcessEnvironment::systemEnvironment();
        base.insert("BLUEPRINT_AI_API_KEY", "unit-test-secret");
        base.insert("OPENAI_API_KEY", "unit-test-secret");
        const QString compilerDir = QFileInfo(QStringLiteral(BLUEPRINT_TEST_CXX)).absolutePath();
        if (realKit.abi == ToolchainAbi::MinGW) {
            // A cached compiler directory is only trusted when it matches a
            // configured or detected MinGW toolchain.
            const QProcessEnvironment untrusted = BuildEnvironment::buildRuntimeEnvironment(
                realKit, QStringLiteral(BLUEPRINT_TEST_CXX), base, &error);
            QVERIFY(untrusted.isEmpty());
            QVERIFY2(error.contains("MinGW"), qPrintable(error));
            const QProcessEnvironment wrongDir = BuildEnvironment::buildRuntimeEnvironment(
                realKit, QStringLiteral(BLUEPRINT_TEST_CXX), base, &error,
                {QStringLiteral("C:/untrusted/mingw/bin")});
            QVERIFY(wrongDir.isEmpty());
            QVERIFY(!error.isEmpty());
        }
        const QProcessEnvironment runtime = BuildEnvironment::buildRuntimeEnvironment(
            realKit, QStringLiteral(BLUEPRINT_TEST_CXX), base, &error, {compilerDir});
        QVERIFY2(!runtime.isEmpty() && error.isEmpty(), qPrintable(error));
        QVERIFY(!runtime.contains("BLUEPRINT_AI_API_KEY"));
        QVERIFY(!runtime.contains("OPENAI_API_KEY"));
        const QString path = runtime.value(QStringLiteral("PATH"));
        QVERIFY(path.contains(QDir::toNativeSeparators(realKit.binDir)));
        if (realKit.abi == ToolchainAbi::MinGW)
            QVERIFY(path.contains(QDir::toNativeSeparators(compilerDir)));
        QCOMPARE(runtime.value(QStringLiteral("QT_PLUGIN_PATH")), QDir::toNativeSeparators(realKit.pluginsDir));
    }

    void asyncDetectionUpdatesUiAndDiscardsStaleResult()
    {
        QTemporaryDir settingsDir;
        QVERIFY(settingsDir.isValid());
        const auto previousOrg = QCoreApplication::organizationName();
        const auto previousApp = QCoreApplication::applicationName();
        QCoreApplication::setOrganizationName(QStringLiteral("QtBlueprintGeneratorTests"));
        QCoreApplication::setApplicationName(QStringLiteral("BuildEnvironmentDetectionTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        QSettings().clear();
        const auto restore = qScopeGuard([previousOrg, previousApp] {
            QCoreApplication::setOrganizationName(previousOrg);
            QCoreApplication::setApplicationName(previousApp);
        });

        MainWindow window;
        auto *cmake = window.findChild<QLineEdit *>(QStringLiteral("cmakeExecutableEdit"));
        auto *qt = window.findChild<QLineEdit *>(QStringLiteral("qtPrefixEdit"));
        auto *ninja = window.findChild<QLineEdit *>(QStringLiteral("ninjaExecutableEdit"));
        auto *mingw = window.findChild<QLineEdit *>(QStringLiteral("mingwBinDirEdit"));
        auto *generator = window.findChild<QLineEdit *>(QStringLiteral("buildGeneratorEdit"));
        auto *detect = window.findChild<QPushButton *>(QStringLiteral("detectBuildEnvironmentButton"));
        auto *status = window.findChild<QLabel *>(QStringLiteral("buildEnvironmentStatus"));
        auto *presets = window.findChild<QComboBox *>(QStringLiteral("buildPresetCombo"));
        QVERIFY(cmake && qt && ninja && mingw && generator && detect && status && presets);
        cmake->setText(QStringLiteral(BLUEPRINT_TEST_CMAKE));
        qt->setText(QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT));
        ninja->setText(QStringLiteral(BLUEPRINT_TEST_NINJA));
        mingw->setText(QFileInfo(QStringLiteral(BLUEPRINT_TEST_CXX)).absolutePath());

        // Detection runs on a worker thread: the UI is not blocked and shows
        // progress. Changing settings before completion discards the stale result.
        detect->click();
        QVERIFY(!detect->isEnabled());
        QVERIFY(status->text().contains(QStringLiteral("Detecting")));
        generator->setText(QStringLiteral("Ninja"));
        QTRY_VERIFY_WITH_TIMEOUT(detect->isEnabled(), 60000);
        QVERIFY2(status->text().contains(QStringLiteral("changed during detection")), qPrintable(status->text()));
        QCOMPARE(presets->count(), 0);

        detect->click();
        QTRY_VERIFY_WITH_TIMEOUT(detect->isEnabled() && presets->count() > 0, 60000);
        QVERIFY2(status->text().contains(QStringLiteral("kit(s)")), qPrintable(status->text()));
        QVERIFY(presets->isEnabled());
        QVERIFY(presets->itemText(0).contains(QStringLiteral("Recommended")));
        QCOMPARE(presets->currentIndex(), -1);
        presets->setCurrentIndex(0);
        emit presets->activated(0);
        QVERIFY(presets->currentText().contains(QStringLiteral("Recommended")));
    }

    void manualVisualStudioBuildForwardsPlatformAndConfiguration()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto workspace = temp.filePath("workspace");
        const auto build = temp.filePath("build");
        QVERIFY(QDir().mkpath(workspace + "/generated-project"));
        QVERIFY(QDir().mkpath(build));
        QVERIFY(writeBytes(workspace + "/generated-project/CMakeLists.txt", "project(GeneratedBlueprint)\n"));
        MainWindow window;
        window.setBuildToolConfiguration(QCoreApplication::applicationFilePath(), {});
        auto *configuration = window.findChild<QComboBox *>("buildConfigurationCombo");
        auto *action = window.findChild<QAction *>("toolbarBuildAction");
        QVERIFY(configuration && action);
        configuration->setCurrentText("Debug");
        for (const auto &[name, value] : QList<QPair<QString, QString>>{
                 {"workspacePathEdit", workspace}, {"buildDirectoryEdit", build},
                 {"buildGeneratorEdit", "Visual Studio 17 2022"}, {"buildGeneratorPlatformEdit", "x64"}}) {
            auto *field = window.findChild<QLineEdit *>(name);
            QVERIFY(field);
            field->setText(value);
        }
        QVERIFY(action->isEnabled());
        action->trigger();
        QFile configureArgs(build + "/configure.args");
        QFile buildArgs(build + "/build.args");
        QTRY_VERIFY_WITH_TIMEOUT(buildArgs.exists() && action->isEnabled(), 15000);
        QVERIFY(configureArgs.open(QIODevice::ReadOnly));
        QVERIFY(buildArgs.open(QIODevice::ReadOnly));
        QVERIFY(configureArgs.readAll().contains("-G\nVisual Studio 17 2022\n-A\nx64"));
        QVERIFY(buildArgs.readAll().contains("--config\nDebug"));
    }

    void detectionWithExplicitPaths()
    {
        DetectionOptions options;
        options.explicitSettings.cmakeExecutable = QStringLiteral(BLUEPRINT_TEST_CMAKE);
        options.explicitSettings.qtPrefixPath = QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT);
        options.explicitSettings.ninjaExecutable = QStringLiteral(BLUEPRINT_TEST_NINJA);
        options.explicitSettings.mingwBinDir = QFileInfo(QStringLiteral(BLUEPRINT_TEST_CXX)).absolutePath();
        options.environment = QProcessEnvironment::systemEnvironment();
        options.scanStandardSystemLocations = false;
        const BuildEnvironmentSnapshot snapshot = BuildEnvironment::detect(options);
        QVERIFY2(snapshot.cmake.found && snapshot.cmake.supportedVersion, qPrintable(snapshot.cmake.error));
        QVERIFY(snapshot.cmake.version >= QVersionNumber(3, 22));
        QVERIFY(!snapshot.qtKits.isEmpty());
        QVERIFY(snapshot.qtKits.first().valid);
        QVERIFY(snapshot.ninja.found);
        QVERIFY(!snapshot.presets.isEmpty());
        QVERIFY(snapshot.presets.first().recommended);
    }

    void failureClassificationAndSettings()
    {
        BuildResult missingQt;
        missingQt.standardError = QStringLiteral("Could not find a package configuration file provided by \"Qt6\"\n");
        missingQt.error = QStringLiteral("configure failed");
        QCOMPARE(BuildEnvironment::classifyBuildFailure(missingQt), BuildFailureCategory::MissingQt6);
        BuildResult compile;
        compile.configureStarted = true;
        compile.configureExitCode = 1;
        compile.error = QStringLiteral("configure failed");
        compile.standardError = QStringLiteral("main.cpp:3: error: expected expression\n");
        QCOMPARE(BuildEnvironment::classifyBuildFailure(compile), BuildFailureCategory::CompileOrLinkError);
        BuildResult abi;
        abi.standardError = QStringLiteral("LNK1112: module machine type 'x64' conflicts with target machine type 'X86'\n");
        QCOMPARE(BuildEnvironment::classifyBuildFailure(abi), BuildFailureCategory::AbiMismatch);

        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QSettings settings(temp.filePath("settings.ini"), QSettings::IniFormat);
        ExplicitBuildSettings values;
        values.cmakeExecutable = QStringLiteral("C:/CMake/bin/cmake.exe");
        values.generator = QStringLiteral("Ninja");
        values.buildConfiguration = QStringLiteral("Debug");
        values.qtPrefixPath = QStringLiteral("C:/Qt/6.9.3/mingw_64");
        values.selectedPresetId = QStringLiteral("preset-1");
        values.extraConfigureArguments = {QStringLiteral("-DFOO=1")};
        BuildEnvironment::saveSettings(settings, values);
        const ExplicitBuildSettings loaded = BuildEnvironment::loadSavedSettings(settings);
        QCOMPARE(loaded.cmakeExecutable, values.cmakeExecutable);
        QCOMPARE(loaded.generator, values.generator);
        QCOMPARE(loaded.buildConfiguration, values.buildConfiguration);
        QCOMPARE(loaded.qtPrefixPath, values.qtPrefixPath);
        QCOMPARE(loaded.selectedPresetId, values.selectedPresetId);
        QCOMPARE(loaded.extraConfigureArguments, values.extraConfigureArguments);
        BuildEnvironment::clearSavedSettings(settings);
        QVERIFY(BuildEnvironment::loadSavedSettings(settings).generator.isEmpty());
    }

    void capturedEnvironmentStripsCredentials()
    {
        const QProcessEnvironment env = BuildEnvironment::parseCapturedEnvironmentOutput(
            "Path=C:\\Windows\\System32\nFOO=bar\nBLUEPRINT_AI_API_KEY=secret\nOPENAI_API_KEY=secret\n");
        QCOMPARE(env.value("FOO"), QStringLiteral("bar"));
        QVERIFY(!env.contains("BLUEPRINT_AI_API_KEY"));
        QVERIFY(!env.contains("OPENAI_API_KEY"));
    }
};

int main(int argc, char **argv)
{
    QApplication application(argc, argv);
    const auto args = application.arguments();
    if (args.size() >= 5 && args[1] == "-S" && args[3] == "-B")
        return writeBytes(args[4] + "/configure.args", args.join('\n').toUtf8()) ? 0 : 1;
    if (args.size() >= 3 && args[1] == "--build")
        return writeBytes(args[2] + "/build.args", args.join('\n').toUtf8()) ? 0 : 1;
    BuildEnvironmentTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_build_environment.moc"
