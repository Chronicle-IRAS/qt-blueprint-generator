#include "workspace/build_deploy.h"
#include "workspace/build_environment.h"
#include "workspace/build_service.h"
#include "workspace/runtime_launcher.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <filesystem>

namespace {
#ifdef Q_OS_WIN
const QString appName = QStringLiteral("generated_app.exe");
#else
const QString appName = QStringLiteral("generated_app");
#endif

bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QByteArray minimalPe(quint16 machine)
{
    QByteArray bytes(0x60, '\0');
    bytes[0] = 'M'; bytes[1] = 'Z';
    const quint32 peOffset = 0x40;
    bytes[0x3C] = char(peOffset);
    bytes[peOffset] = 'P'; bytes[peOffset + 1] = 'E';
    bytes[peOffset + 4] = char(machine & 0xff);
    bytes[peOffset + 5] = char((machine >> 8) & 0xff);
    return bytes;
}

struct DeployFixture
{
    QTemporaryDir root;
    DeployRequest request;
    QString target;

    bool setCompiler(const QString &compiler) const
    {
        return writeBytes(request.buildDirectory + "/CMakeCache.txt",
            "CMAKE_HOME_DIRECTORY:INTERNAL=" + request.sourceDirectory.toUtf8()
            + "\nCMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\nCMAKE_GENERATOR:INTERNAL=Ninja\n"
            + "Qt6_DIR:PATH=" + request.qtKit.qt6Dir.toUtf8()
            + "\nCMAKE_CXX_COMPILER:FILEPATH=" + compiler.toUtf8() + "\n");
    }

    bool prepare(const QString &qt6Dir, const QString &kitRoot)
    {
        if (!root.isValid()) return false;
        const QString base = QFileInfo(root.path()).canonicalFilePath();
        if (base.isEmpty()) return false;
        request.sourceDirectory = base + "/workspace/generated-project";
        request.buildDirectory = base + "/build";
        request.targetDirectory = base + "/deployed-new";
        request.executablePath = request.buildDirectory + "/" + appName;
        request.qtKit = BuildEnvironment::inspectQtKit(kitRoot);
        request.licenseNotice = BuildDeployService::defaultLicenseNotice();
        target = request.targetDirectory;
        QFile original(QCoreApplication::applicationFilePath());
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!original.open(QIODevice::ReadOnly) || !hash.addData(&original)) return false;
        request.expectedDigest = hash.result();
        return QDir().mkpath(request.sourceDirectory) && QDir().mkpath(request.buildDirectory)
            && writeBytes(request.sourceDirectory + "/CMakeLists.txt", "project(GeneratedBlueprint)\n")
            && writeBytes(request.buildDirectory + "/CMakeCache.txt",
                "CMAKE_HOME_DIRECTORY:INTERNAL=" + request.sourceDirectory.toUtf8()
                + "\nCMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\nCMAKE_GENERATOR:INTERNAL=Ninja\n"
                + "Qt6_DIR:PATH=" + qt6Dir.toUtf8() + "\n")
            && QFile::copy(QCoreApplication::applicationFilePath(), request.executablePath);
    }
};
}

class BuildDeployTest final : public QObject
{
    Q_OBJECT
private slots:
    void rejectsNonEmptyTargetAndUnmatchedToolchain()
    {
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        BuildDeployService service;

        QVERIFY(QDir().mkpath(f.target));
        const QString existing = f.target + "/keep.txt";
        QVERIFY(writeBytes(existing, "keep"));
        QString error;
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("empty", Qt::CaseInsensitive));
        QVERIFY(!service.isRunning());
        QCOMPARE(QFileInfo(existing).isFile(), true);
        QVERIFY(!QFileInfo::exists(f.target + "/" + appName));
    }

    void rejectsWindeployqtOutsideMatchedKit()
    {
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        f.request.qtKit.windeployqtPath = QCoreApplication::applicationFilePath();
        QString error;
        BuildDeployService service;
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("windeployqt"));
        QVERIFY(!QFileInfo::exists(f.target));
    }

    void rejectsKitPathListSeparatorBeforeWriting()
    {
        DeployFixture f;
        QVERIFY(f.root.isValid());
        const auto kit = f.root.filePath(QStringLiteral("Qt") + QDir::listSeparator() + "kit");
        const auto qt6Dir = kit + "/lib/cmake/Qt6";
        QVERIFY(QDir().mkpath(qt6Dir));
        QVERIFY(QDir().mkpath(kit + "/bin"));
        QVERIFY(writeBytes(qt6Dir + "/Qt6Config.cmake", "set(Qt6_VERSION 6.9.3)\n"));
        QVERIFY(writeBytes(qt6Dir + "/Qt6WidgetsConfig.cmake", {}));
        QVERIFY(writeBytes(kit + "/bin/windeployqt.exe", minimalPe(0x8664)));
        QVERIFY(f.prepare(qt6Dir, kit));
        QVERIFY(f.request.qtKit.valid);
        QCOMPARE(f.request.qtKit.binDir, kit + "/bin");

        BuildDeployService service;
        QString error;
        QVERIFY(!service.start(f.request, &error));
        QVERIFY2(error.contains("bin directory is not trusted"), qPrintable(error));
        QVERIFY(!QFileInfo::exists(f.target));
    }

    void rejectsCacheWithDifferentQtKit()
    {
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral("C:/Qt/other/lib/cmake/Qt6"), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        BuildDeployService service;
        QString error;
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("Qt6_DIR"));
        QVERIFY(!QFileInfo::exists(f.target));
    }

    void rejectsCacheProjectNameAndSourceDirectory()
    {
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        const QString cache = f.request.buildDirectory + "/CMakeCache.txt";
        BuildDeployService service;
        QString error;

        QVERIFY(writeBytes(cache,
            "CMAKE_HOME_DIRECTORY:INTERNAL=" + f.request.sourceDirectory.toUtf8()
            + "\nCMAKE_PROJECT_NAME:STATIC=OtherProject\nQt6_DIR:PATH=" + QByteArray(BLUEPRINT_TEST_QT6_DIR) + "\n"));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("GeneratedBlueprint"));
        QVERIFY(!QFileInfo::exists(f.target));

        QVERIFY(writeBytes(cache,
            "CMAKE_HOME_DIRECTORY:INTERNAL=" + (f.request.sourceDirectory + "-other").toUtf8()
            + "\nCMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\nQt6_DIR:PATH=" + QByteArray(BLUEPRINT_TEST_QT6_DIR) + "\n"));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("different generated project"));
        QVERIFY(!QFileInfo::exists(f.target));

        QVERIFY(writeBytes(cache,
            "CMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\nQt6_DIR:PATH=" + QByteArray(BLUEPRINT_TEST_QT6_DIR) + "\n"));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("source directory"));
        QVERIFY(!QFileInfo::exists(f.target));
    }

    void rejectsHardLinkedAndNonPeExecutables()
    {
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        BuildDeployService service;
        QString error;

        const QString appLink = f.request.executablePath + ".link";
        std::error_code ec;
        std::filesystem::create_hard_link(
            QFileInfo(f.request.executablePath).filesystemFilePath(),
            QFileInfo(appLink).filesystemFilePath(), ec);
        if (!ec) {
            QVERIFY(!service.start(f.request, &error));
            QVERIFY(error.contains("Could not verify"));
            QVERIFY(!QFileInfo::exists(f.target));
            QFile::remove(appLink);
        }
        QVERIFY(writeBytes(f.request.executablePath, "#!/bin/sh\nexit 0\n"));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("Could not verify"));
        // A valid PE for the wrong architecture is rejected too.
        QVERIFY(writeBytes(f.request.executablePath, minimalPe(0x014c)));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(error.contains("architecture") || error.contains("Could not verify"));
        QVERIFY(!QFileInfo::exists(f.target));

        // Windeployqt must be a plain PE file inside the trusted kit bin dir.
        const QString fakeRoot = f.root.filePath("fake-kit");
        QVERIFY(QDir().mkpath(fakeRoot + "/bin"));
        const QString fakeDeploy = fakeRoot + "/bin/windeployqt.exe";
        QVERIFY(writeBytes(fakeDeploy, minimalPe(0x8664)));
        DeployFixture toolFixture;
        QVERIFY(toolFixture.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(toolFixture.request.qtKit.valid);
        toolFixture.request.qtKit.rootDir = fakeRoot;
        toolFixture.request.qtKit.binDir = fakeRoot + "/bin";
        toolFixture.request.qtKit.windeployqtPath = fakeDeploy;
        if (!QFileInfo::exists(toolFixture.request.executablePath))
            QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), toolFixture.request.executablePath));

        const QString deployLink = fakeRoot + "/bin/windeployqt-link.exe";
        std::filesystem::create_hard_link(
            QFileInfo(fakeDeploy).filesystemFilePath(),
            QFileInfo(deployLink).filesystemFilePath(), ec);
        if (!ec) {
            QVERIFY(!service.start(toolFixture.request, &error));
            QVERIFY2(error.contains("windeployqt") && error.contains("hard links"), qPrintable(error));
            QVERIFY(!QFileInfo::exists(toolFixture.target));
            QFile::remove(deployLink);
        }
        QVERIFY(writeBytes(fakeDeploy, "#!/bin/sh\n"));
        QVERIFY(!service.start(toolFixture.request, &error));
        QVERIFY2(error.contains("windeployqt") && error.contains("PE"), qPrintable(error));
        QVERIFY(!QFileInfo::exists(toolFixture.target));
    }

    void rejectsTargetOutsideNewOrEmptyDirectory()
    {
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        BuildDeployService service;
        QString error;
        QFile targetFile(f.root.filePath("target-file"));
        QVERIFY(targetFile.open(QIODevice::WriteOnly));
        targetFile.close();
        auto request = f.request;
        request.targetDirectory = targetFile.fileName();
        QVERIFY(!service.start(request, &error));
        QVERIFY(error.contains("new or empty"));

        request.targetDirectory = f.request.buildDirectory;
        QVERIFY(!service.start(request, &error));
        QVERIFY(error.contains("build directory"));

        request.targetDirectory = f.request.buildDirectory + "/deploy-inside";
        QVERIFY(!service.start(request, &error));
        QVERIFY(error.contains("build directory"));
        QVERIFY(!QFileInfo::exists(request.targetDirectory));
    }

    void rejectsWorkspaceAndBlueprintTargets()
    {
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        BuildDeployService service;
        QString error;

        auto request = f.request;
        request.targetDirectory = QFileInfo(f.request.sourceDirectory).absolutePath() + "/deploy";
        QVERIFY(!service.start(request, &error));
        QVERIFY2(error.contains("workspace", Qt::CaseInsensitive), qPrintable(error));
        QVERIFY(!QFileInfo::exists(request.targetDirectory));

        const QString customWorkspace = QFileInfo(f.root.path()).canonicalFilePath() + "/custom-workspace";
        QVERIFY(QDir().mkpath(customWorkspace));
        request = f.request;
        request.workspaceDirectory = customWorkspace;
        request.targetDirectory = customWorkspace + "/deploy";
        QVERIFY(!service.start(request, &error));
        QVERIFY2(error.contains("workspace", Qt::CaseInsensitive), qPrintable(error));
        QVERIFY(!QFileInfo::exists(request.targetDirectory));

        const QString blueprintDir = QFileInfo(f.root.path()).canonicalFilePath() + "/project/blueprint";
        QVERIFY(QDir().mkpath(blueprintDir));
        QVERIFY(writeBytes(blueprintDir + "/blueprint.json", "{}\n"));
        request = f.request;
        request.targetDirectory = blueprintDir + "/deploy";
        QVERIFY(!service.start(request, &error));
        QVERIFY2(error.contains("blueprint", Qt::CaseInsensitive), qPrintable(error));
        QVERIFY(!QFileInfo::exists(request.targetDirectory));

        const QString explicitBlueprint = QFileInfo(f.root.path()).canonicalFilePath() + "/explicit-bp";
        QVERIFY(QDir().mkpath(explicitBlueprint));
        request = f.request;
        request.blueprintDirectory = explicitBlueprint;
        request.targetDirectory = explicitBlueprint + "/deploy";
        QVERIFY(!service.start(request, &error));
        QVERIFY2(error.contains("blueprint", Qt::CaseInsensitive), qPrintable(error));
        QVERIFY(!QFileInfo::exists(request.targetDirectory));
    }

    void rejectsLongPathReparsePointOnWindows()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");

        const QString base = QFileInfo(f.root.path()).canonicalFilePath();
        const QString realTarget = base + "/real-target";
        QVERIFY(QDir().mkpath(realTarget));
        const QString deepParent = base + "/" + QString(120, QLatin1Char('a')) + "/" + QString(120, QLatin1Char('b'));
        QVERIFY(QDir().mkpath(deepParent));
        const QString junction = deepParent + "/junc";
        QVERIFY(junction.size() >= 260);
        if (QProcess::execute(QStringLiteral("cmd.exe"),
                {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                 QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(junction),
                 QDir::toNativeSeparators(realTarget)}) != 0)
            QSKIP("Long-path directory junction creation unavailable");
        const auto cleanup = qScopeGuard([&] { QDir().rmdir(junction); });

        QString error;
        auto deployRequest = f.request;
        deployRequest.targetDirectory = junction + "/deploy";
        BuildDeployService deployService;
        QVERIFY(!deployService.start(deployRequest, &error));
        QVERIFY2(error.contains("reparse", Qt::CaseInsensitive) || error.contains("symbolic", Qt::CaseInsensitive),
                 qPrintable(error));
        QVERIFY(!QFileInfo::exists(realTarget + "/deploy"));

        BuildService buildService;
        BuildRequest buildRequest;
        buildRequest.cmakeExecutable = QStringLiteral(BLUEPRINT_TEST_CMAKE);
        buildRequest.sourceDirectory = f.request.sourceDirectory;
        buildRequest.buildDirectory = junction + "/build";
        BuildService::InvalidField invalidField = BuildService::InvalidField::None;
        QVERIFY(!buildService.start(buildRequest, &error, &invalidField));
        QCOMPARE(invalidField, BuildService::InvalidField::BuildDirectory);
        QVERIFY2(error.contains("reparse", Qt::CaseInsensitive) || error.contains("links", Qt::CaseInsensitive),
                 qPrintable(error));
#else
        QSKIP("Windows long-path reparse point check");
#endif
    }

    void survivesDeletionDuringOutputSignal()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");

        auto *service = new BuildDeployService();
        QPointer<BuildDeployService> guard(service);
        bool finishedEmitted = false;
        const auto destroyOnOutput = [service, &guard](const QString &) {
            if (guard)
                delete service;
        };
        QObject::connect(service, &BuildDeployService::standardOutput, service, destroyOnOutput);
        QObject::connect(service, &BuildDeployService::standardError, service, destroyOnOutput);
        QObject::connect(service, &BuildDeployService::finished, service, [&finishedEmitted](const DeployResult &) {
            finishedEmitted = true;
        });

        QString error;
        QVERIFY2(service->start(f.request, &error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(guard.isNull() || finishedEmitted, 90000);
        QCoreApplication::processEvents();
        if (guard.isNull())
            QVERIFY(!finishedEmitted);
        else
            delete guard.data();
#else
        QSKIP("Windows windeployqt deployment test");
#endif
    }

    void buildServiceRejectsTraversalAndStripsCustomEnvironmentCredentials()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString base = QFileInfo(temp.path()).canonicalFilePath();
        const QString src = base + "/src";
        const QString sub = base + "/sub";
        QVERIFY(QDir().mkpath(src) && QDir().mkpath(sub));
        QVERIFY(writeBytes(src + "/CMakeLists.txt",
            "cmake_minimum_required(VERSION 3.22)\n"
            "project(EnvCheck LANGUAGES NONE)\n"
            "message(STATUS \"KEY=[$ENV{BLUEPRINT_AI_API_KEY}] ALIAS=[$ENV{BLUEPRINT_ALIAS_KEY}] KEEP=[$ENV{BLUEPRINT_TEST_KEEP}]\")\n"));

        BuildService service;
        BuildRequest req;
        req.cmakeExecutable = QStringLiteral(BLUEPRINT_TEST_CMAKE);
        req.sourceDirectory = src;
        req.buildDirectory = sub + "/../build-via-dotdot";
        QString error;
        BuildService::InvalidField invalidField = BuildService::InvalidField::None;
        QVERIFY(!service.start(req, &error, &invalidField));
        QCOMPARE(invalidField, BuildService::InvalidField::BuildDirectory);
        QVERIFY2(error.contains("traversal", Qt::CaseInsensitive), qPrintable(error));

        req.sourceDirectory = sub + "/../src";
        req.buildDirectory = base + "/build";
        QVERIFY(!service.start(req, &error, &invalidField));
        QCOMPARE(invalidField, BuildService::InvalidField::SourceDirectory);
        QVERIFY2(error.contains("traversal", Qt::CaseInsensitive), qPrintable(error));

#ifdef Q_OS_WIN
        req.sourceDirectory = src;
        req.buildDirectory = QStringLiteral("//server/share/build");
        QVERIFY(!service.start(req, &error, &invalidField));
        QCOMPARE(invalidField, BuildService::InvalidField::BuildDirectory);

        req.buildDirectory = QStringLiteral("\\\\?\\C:\\build");
        QVERIFY(!service.start(req, &error, &invalidField));
        QCOMPARE(invalidField, BuildService::InvalidField::BuildDirectory);
#endif

        if (QStringLiteral(BLUEPRINT_TEST_CMAKE).isEmpty())
            QSKIP("CMake executable not configured");
        req.sourceDirectory = src;
        req.buildDirectory = base + "/env-build";
        const QString ninja = QStringLiteral(BLUEPRINT_TEST_NINJA);
        if (QFileInfo(ninja).fileName().contains(QStringLiteral("ninja"), Qt::CaseInsensitive))
            req.configureArguments = {QStringLiteral("-G"), QStringLiteral("Ninja"),
                                      QStringLiteral("-DCMAKE_MAKE_PROGRAM=") + ninja};
        QProcessEnvironment customEnv = QProcessEnvironment::systemEnvironment();
        customEnv.insert(QStringLiteral("BLUEPRINT_AI_API_KEY"), QStringLiteral("test-placeholder-token-123"));
        customEnv.insert(QStringLiteral("BLUEPRINT_ALIAS_KEY"), QStringLiteral("test-placeholder-token-123"));
        customEnv.insert(QStringLiteral("BLUEPRINT_TEST_KEEP"), QStringLiteral("kept-value"));
        req.environment = customEnv;

        QSignalSpy done(&service, &BuildService::finished);
        QVERIFY2(service.start(req, &error, &invalidField), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 60000);
        const auto result = qvariant_cast<BuildResult>(done.first().at(0));
        QVERIFY2(result.configureStarted, qPrintable(result.error));
        QVERIFY2(result.standardOutput.contains(QStringLiteral("KEY=[] ALIAS=[] KEEP=[kept-value]")),
                 qPrintable(result.standardOutput + "\n" + result.standardError));
        QVERIFY(!result.standardOutput.contains(QStringLiteral("test-placeholder-token-123")));
        QVERIFY(!result.standardError.contains(QStringLiteral("test-placeholder-token-123")));
    }

    void rejectsChangedBinaryBeforeCreatingDestination()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        QFile binary(f.request.executablePath);
        QVERIFY(binary.open(QIODevice::Append));
        QCOMPARE(binary.write("changed"), 7);
        binary.close();
        QCOMPARE(BuildEnvironment::detectPeArchitecture(f.request.executablePath), f.request.qtKit.arch);
        BuildDeployService service;
        QString error;
        QVERIFY(!service.start(f.request, &error));
        QVERIFY2(error.contains("generated_app"), qPrintable(error));
        QVERIFY(!QFileInfo::exists(f.target));
#endif
    }

    void rejectsDifferentToolInMatchedKit()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        f.request.qtKit.windeployqtPath = QDir(f.request.qtKit.binDir).filePath("Qt6Core.dll");
        QVERIFY(QFileInfo::exists(f.request.qtKit.windeployqtPath));
        BuildDeployService service;
        QString error;
        QVERIFY(!service.start(f.request, &error));
        QVERIFY2(error.contains("windeployqt"), qPrintable(error));
        QVERIFY(!QFileInfo::exists(f.target));
#else
        QSKIP("Windows deployment tool");
#endif
    }

    void preservesConfigCreatedDuringDeployment()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        BuildDeployService service;
        QSignalSpy done(&service, &BuildDeployService::finished);
        QString error;
        QVERIFY2(service.start(f.request, &error), qPrintable(error));
        QFile config(f.target + "/qt.conf");
        QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QCOMPARE(config.write("keep"), 4);
        config.close();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 90000);
        const auto result = qvariant_cast<DeployResult>(done.first().at(0));
        QVERIFY(!result.success);
        QVERIFY2(result.error.contains("qt.conf"), qPrintable(result.error));
        QVERIFY(config.open(QIODevice::ReadOnly));
        QCOMPARE(config.readAll(), QByteArray("keep"));
#else
        QSKIP("Windows deployment tool");
#endif
    }

    void deploysWithRecordedMinGWOutsidePath()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        if (f.request.qtKit.abi != ToolchainAbi::MinGW || f.request.qtKit.windeployqtPath.isEmpty())
            QSKIP("Requires a MinGW Qt kit with windeployqt");
        const auto compiler = QDir::fromNativeSeparators(QStringLiteral(BLUEPRINT_TEST_CXX));
        QVERIFY(f.setCompiler(compiler));

        BuildRequest build;
        build.sourceDirectory = f.request.sourceDirectory;
        build.buildDirectory = f.request.buildDirectory;
        BuildResult result;
        result.success = result.configureStarted = result.buildStarted = true;
        result.configureExitCode = result.buildExitCode = 0;
        BuildEnvironmentSnapshot trusted;
        trusted.qtKits = {f.request.qtKit};
        trusted.mingwToolchains = {BuildEnvironment::inspectMinGWBinDirectory(QFileInfo(compiler).absolutePath())};

        const auto oldPath = qgetenv("PATH");
        const auto restorePath = qScopeGuard([&] { qputenv("PATH", oldPath); });
        const auto windows = qgetenv("SystemRoot");
        QVERIFY(!windows.isEmpty());
        QVERIFY(qputenv("PATH", windows + "\\System32;" + windows));

        RuntimeLauncher launcher;
        launcher.setTrustedEnvironment(trusted);
        QString error;
        QVERIFY2(launcher.recordBuild(build, result, &error), qPrintable(error));
        QCOMPARE(launcher.trustedMinGWCompiler(), compiler);
        f.request.trustedMinGWCompiler = launcher.trustedMinGWCompiler();
        launcher.invalidate();
        QVERIFY(launcher.trustedMinGWCompiler().isEmpty());

        BuildDeployService service;
        QSignalSpy done(&service, &BuildDeployService::finished);
        QVERIFY2(service.start(f.request, &error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 90000);
        const auto deployed = qvariant_cast<DeployResult>(done.first().first());
        QVERIFY2(deployed.success, qPrintable(deployed.error));
        QVERIFY(QFileInfo::exists(f.target + "/libstdc++-6.dll"));
        QVERIFY(QFileInfo::exists(f.target + "/libwinpthread-1.dll"));
        QVERIFY(QFileInfo::exists(f.target + "/qt.conf"));
        QCOMPARE(qgetenv("PATH"), windows + "\\System32;" + windows);
#else
        QSKIP("Windows MinGW deployment test");
#endif
    }

    void rejectsUntrustedOrChangedMinGWCompilerBeforeWriting()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        if (f.request.qtKit.abi != ToolchainAbi::MinGW || f.request.qtKit.windeployqtPath.isEmpty())
            QSKIP("Requires a MinGW Qt kit with windeployqt");
        const auto compiler = QStringLiteral(BLUEPRINT_TEST_CXX);
        BuildDeployService service;
        QString error;
        // A valid executable in the cache cannot supply a trusted directory on its own.
        QVERIFY(f.setCompiler(compiler));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY2(error.contains("MinGW"), qPrintable(error));
        QVERIFY(!QFileInfo::exists(f.target));

        f.request.trustedMinGWCompiler = compiler;
        QVERIFY(f.setCompiler(f.request.executablePath));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY2(error.contains("MinGW"), qPrintable(error));
        QVERIFY(!QFileInfo::exists(f.target));
        QVERIFY(f.setCompiler({}));
        QVERIFY(!service.start(f.request, &error));
        QVERIFY(!QFileInfo::exists(f.target));
#else
        QSKIP("Windows MinGW deployment test");
#endif
    }

    void deploysMatchingKitIntoNewDirectory()
    {
#ifdef Q_OS_WIN
        DeployFixture f;
        QVERIFY(f.prepare(QStringLiteral(BLUEPRINT_TEST_QT6_DIR), QStringLiteral(BLUEPRINT_TEST_QT_KIT_ROOT)));
        QVERIFY(f.request.qtKit.valid);
        if (f.request.qtKit.windeployqtPath.isEmpty()) QSKIP("windeployqt is not available in this Qt kit");
        QVERIFY(f.request.qtKit.windeployqtPath.endsWith("windeployqt.exe", Qt::CaseInsensitive));
        BuildDeployService service;
        QSignalSpy done(&service, &BuildDeployService::finished);
        QString error;
        QVERIFY2(service.start(f.request, &error), qPrintable(error));
        QVERIFY(service.isRunning());
        QVERIFY(!service.start(f.request));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 90000);
        const auto result = qvariant_cast<DeployResult>(done.first().at(0));
        QVERIFY2(result.success, qPrintable(result.error));
        QVERIFY(!service.isRunning());
        QVERIFY(QFileInfo::exists(f.target + "/" + appName));
        QVERIFY(QFileInfo::exists(f.target + "/Qt6Core.dll"));
        QVERIFY(QFileInfo::exists(f.target + "/platforms/qwindows.dll"));
        QVERIFY(QFileInfo::exists(f.target + "/qt.conf"));
        QVERIFY(QFileInfo::exists(f.target + "/" + BuildDeployService::noticeFileName()));
        QFile notice(f.target + "/" + BuildDeployService::noticeFileName());
        QVERIFY(notice.open(QIODevice::ReadOnly));
        const QByteArray text = notice.readAll();
        QVERIFY(text.contains("license") || text.contains("License"));
        QVERIFY(QFileInfo::exists(f.request.buildDirectory + "/" + appName));
#else
        QSKIP("Windows windeployqt deployment test");
#endif
    }
};

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    BuildDeployTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_build_deploy.moc"
