#include "workspace/runtime_launcher.h"
#include "workspace/build_service.h"
#include "workspace/build_environment.h"
#include "ai/ai_credential_store.h"

#include <QProcessEnvironment>
#include <QSettings>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <cstdio>
#include <filesystem>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
#ifdef Q_OS_WIN
const QString appName = QStringLiteral("generated_app.exe");
#else
const QString appName = QStringLiteral("generated_app");
#endif

bool writeFile(const QString &path, const QByteArray &content)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(content) == content.size();
}

struct Fixture
{
    QTemporaryDir root;
    BuildRequest request;
    BuildResult result;
    QString binary;
    QString cache;
    QByteArray contents;

    bool prepare()
    {
        if (!root.isValid()) return false;
        const auto base = QFileInfo(root.path()).canonicalFilePath();
        if (base.isEmpty()) return false;
        request.sourceDirectory = base + "/generated-project";
        request.buildDirectory = base + "/build & run";
        binary = request.buildDirectory + '/' + appName;
        cache = request.buildDirectory + "/CMakeCache.txt";
        contents = "CMAKE_HOME_DIRECTORY:INTERNAL=" + request.sourceDirectory.toUtf8()
                 + "\nCMAKE_PROJECT_NAME:STATIC=GeneratedBlueprint\nCMAKE_GENERATOR:INTERNAL=Ninja\n";
        result.success = result.configureStarted = result.buildStarted = true;
        result.configureExitCode = result.buildExitCode = 0;
        return QDir().mkpath(request.sourceDirectory) && QDir().mkpath(request.buildDirectory)
            && writeFile(request.sourceDirectory + "/CMakeLists.txt", "project(GeneratedBlueprint)\n")
            && writeFile(cache, contents)
            && QFile::copy(QCoreApplication::applicationFilePath(), binary);
    }
};

// A copy of this test executable serves as the generated app. No interpreter,
// build tool, external executable or inherited command line is required.
int runHelper()
{
    const auto vars = QProcessEnvironment::systemEnvironment().toStringList().join('\n');
    if (qEnvironmentVariableIsSet("BLUEPRINT_AI_API_KEY")
        || vars.contains("launcher-test-only") || vars.contains("process-only-draft-key")) return 91;
    const auto args = QCoreApplication::arguments();
    // The same helper also acts as the configure and build executables.
    if (args.size() == 5 && args[1] == "-S" && args[3] == "-B") return 0;
    if (args.size() == 3 && args[1] == "--build") return 0;
    if (args.size() != 1 || QDir::current() != QDir(QCoreApplication::applicationDirPath()))
        return 90;
    std::fputs("helper out", stdout);
    std::fflush(stdout);
    std::fputs("helper err", stderr);
    std::fflush(stderr);
    if (QFileInfo::exists("wait.flag")) {
        QTimer::singleShot(15000, QCoreApplication::instance(), &QCoreApplication::quit);
        return QCoreApplication::exec();
    }
    return QFileInfo::exists("fail.flag") ? 17 : 0;
}
}

class RuntimeLauncherTest final : public QObject
{
    Q_OBJECT
private slots:
    void preservesSingleConfigDebugAndChecksDeploymentIdentity()
    {
        Fixture f;
        QVERIFY(f.prepare());
        QVERIFY(writeFile(f.cache, f.contents + "CMAKE_BUILD_TYPE:STRING=Debug\n"));
        RuntimeLauncher launcher;
        QVERIFY(launcher.recordBuild(f.request, f.result));
        QCOMPARE(launcher.buildConfiguration(), QStringLiteral("Debug"));
        QCOMPARE(launcher.executableDigest().size(), 32);
        QVERIFY(launcher.matchesRecordedBuild());
        QFile file(f.binary);
        QVERIFY(file.open(QIODevice::Append));
        QCOMPARE(file.write("changed"), 7);
        file.close();
        QVERIFY(!launcher.matchesRecordedBuild());
        launcher.invalidate();
        QVERIFY(launcher.executableDigest().isEmpty());
        QVERIFY(!launcher.matchesRecordedBuild());
    }

    void requiresSuccessfulApplicationBuild()
    {
        Fixture f;
        QVERIFY(f.prepare());
        RuntimeLauncher launcher;
        QString error;
        QVERIFY(!launcher.start(&error));
        QVERIFY(!error.isEmpty());
        QVERIFY(launcher.unavailableReason().isEmpty());
        QVERIFY(launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(error.isEmpty() && launcher.unavailableReason().isEmpty());
        QVERIFY(!launcher.requiresSingleConfigBuild());
        QCOMPARE(launcher.executablePath(), f.binary);
        QVERIFY(!launcher.isRunning());
        launcher.invalidate();
        QVERIFY(!launcher.start());

        auto bad = f.result;
        bad.buildExitCode = 1;
        QVERIFY(!launcher.recordBuild(f.request, bad));
        bad = f.result;
        bad.configureStarted = false;
        QVERIFY(!launcher.recordBuild(f.request, bad));
        f.request.buildArguments = {"--parallel", "2", "--target", "generated_app"};
        QVERIFY(launcher.recordBuild(f.request, f.result));
        f.request.buildArguments = {"--target", "scaffold_smoke"};
        QVERIFY(!launcher.recordBuild(f.request, f.result));
        QVERIFY(launcher.executablePath().isEmpty());
        f.request.buildArguments.clear();
        QVERIFY(launcher.recordBuild(f.request, f.result));
        QVERIFY(!launcher.recordBuild(f.request, {}));
        QVERIFY(!launcher.start());
    }

    void doesNotGuessOutputFromOtherDirectoriesOrConfigurations()
    {
        Fixture f;
        QVERIFY(f.prepare());
        RuntimeLauncher launcher;
        auto wrong = f.request;
        wrong.buildDirectory = ".";
        QVERIFY(!launcher.recordBuild(wrong, f.result));
        wrong.buildDirectory = f.request.buildDirectory + "/../build & run";
        QVERIFY(!launcher.recordBuild(wrong, f.result));
        wrong.buildDirectory = wrong.sourceDirectory;
        QVERIFY(!launcher.recordBuild(wrong, f.result));
        QVERIFY(writeFile(f.cache, f.contents + "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release\n"));
        QString error;
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(error.contains("Ninja"));
        QVERIFY(launcher.requiresSingleConfigBuild());
        QCOMPARE(launcher.unavailableReason(), error);
        launcher.invalidate();
        QVERIFY(launcher.unavailableReason().isEmpty());
        QVERIFY(!launcher.requiresSingleConfigBuild());
        QVERIFY(writeFile(f.cache, f.contents + "CMAKE_RUNTIME_OUTPUT_DIRECTORY:PATH=bin\n"));
        QVERIFY(!launcher.recordBuild(f.request, f.result));
        QVERIFY(launcher.requiresSingleConfigBuild());
        const auto wrongSource = QByteArray(f.contents).replace("generated-project", "another-project");
        QVERIFY(writeFile(f.cache, wrongSource));
        QVERIFY(!launcher.recordBuild(f.request, f.result));
        QVERIFY(!launcher.requiresSingleConfigBuild());
        // A stale cache must not cause advice about another project's generator.
        QVERIFY(writeFile(f.cache, "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release\n" + wrongSource));
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(!launcher.requiresSingleConfigBuild());
        QVERIFY(!error.isEmpty() && !error.contains("Ninja"));
        QCOMPARE(launcher.unavailableReason(), error);
        QVERIFY(writeFile(f.cache, f.contents + "CMAKE_CONFIGURATION_TYPES:STRING=\n"));
        QVERIFY(!launcher.recordBuild(f.request, f.result));
        QVERIFY(!launcher.requiresSingleConfigBuild());
        QVERIFY(writeFile(f.cache, f.contents));
        QVERIFY(QDir().mkpath(f.request.buildDirectory + "/Debug"));
        QVERIFY(QFile::rename(f.binary, f.request.buildDirectory + "/Debug/" + appName));
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(!launcher.requiresSingleConfigBuild());
        QVERIFY(error.contains("Could not verify generated_app"));
        QCOMPARE(launcher.unavailableReason(), error);
        QVERIFY(writeFile(f.binary, "#!/bin/sh\nexit 1\n"));
        QVERIFY(QFile::setPermissions(f.binary, QFile::permissions(f.binary) | QFile::ExeOwner));
        QVERIFY(!launcher.recordBuild(f.request, f.result));
        QVERIFY(!launcher.start());
    }

    void detectsChangedBytesAndIdenticalFileReplacement()
    {
        Fixture f;
        QVERIFY(f.prepare());
        RuntimeLauncher launcher;
        QVERIFY(launcher.recordBuild(f.request, f.result));
        const auto original = f.binary + ".original";
        QVERIFY(QFile::rename(f.binary, original));
        QVERIFY(QFile::copy(original, f.binary));
        QString error;
        QVERIFY(!launcher.start(&error));
        QVERIFY(!error.isEmpty());
        QVERIFY(launcher.executablePath().isEmpty());

        QVERIFY(launcher.recordBuild(f.request, f.result));
        QFile modified(f.binary);
        QVERIFY(modified.open(QIODevice::ReadWrite));
        QVERIFY(modified.seek(modified.size() - 1));
        char byte;
        QVERIFY(modified.getChar(&byte));
        QVERIFY(modified.seek(modified.size() - 1));
        QVERIFY(modified.putChar(char(byte ^ 1)));
        modified.close();
        QVERIFY(!launcher.start());
        QVERIFY(!launcher.isRunning());
        QVERIFY(launcher.executablePath().isEmpty());
    }

    void rejectsLinkedDirectory()
    {
        Fixture f;
        QVERIFY(f.prepare());
        RuntimeLauncher launcher;
        QVERIFY(launcher.recordBuild(f.request, f.result));
        const auto original = f.request.buildDirectory + " original";
        QVERIFY(QDir().rename(f.request.buildDirectory, original));
        std::error_code ec;
        std::filesystem::create_directory_symlink(QFileInfo(original).filesystemFilePath(),
                                                  QFileInfo(f.request.buildDirectory).filesystemFilePath(), ec);
        if (ec) QSKIP("Directory symlink creation is unavailable on this system");
        QVERIFY(!launcher.start());
        QVERIFY(!launcher.recordBuild(f.request, f.result));
    }

    void explicitLaunchReportsOutputAndExitStatus()
    {
        Fixture f;
        QVERIFY(f.prepare());
        const QByteArray saved = qgetenv("BLUEPRINT_AI_API_KEY");
        const QByteArray alias = qgetenv("BLUEPRINT_TEST_KEY_ALIAS");
        const auto restore = qScopeGuard([saved, alias] {
            if (alias.isNull()) qunsetenv("BLUEPRINT_TEST_KEY_ALIAS");
            else qputenv("BLUEPRINT_TEST_KEY_ALIAS", alias);
            if (saved.isNull()) qunsetenv("BLUEPRINT_AI_API_KEY");
            else qputenv("BLUEPRINT_AI_API_KEY", saved);
        });
        QVERIFY(qputenv("BLUEPRINT_AI_API_KEY", "launcher-test-only"));
        QVERIFY(qputenv("BLUEPRINT_TEST_KEY_ALIAS", "launcher-test-only"));
        QSettings settings(f.root.filePath("test.ini"), QSettings::IniFormat);
        AiProviderSettings provider;
        provider.credentialSource = AiCredentialSource::Session;
        auto &store = AiCredentialStore::instance();
        QCOMPARE(store.save(settings, provider, QByteArray("process-only-draft-key")).failure,
                 AiCredentialStore::Failure::None);
        const auto clear = qScopeGuard([&] { store.save(settings, provider, QByteArray{}); });
        f.request.cmakeExecutable = f.binary;
        BuildService builder;
        QSignalSpy built(&builder, &BuildService::finished);
        QVERIFY(builder.start(f.request));
        QTRY_COMPARE_WITH_TIMEOUT(built.size(), 1, 10000);
        const auto result = qvariant_cast<BuildResult>(built.first().at(0));
        QVERIFY2(result.success, qPrintable(result.error));
        QCOMPARE(result.configureExitCode, 0);
        QCOMPARE(result.buildExitCode, 0);
        RuntimeLauncher launcher;
        QSignalSpy done(&launcher, &RuntimeLauncher::finished);
        QString output, diagnostic;
        connect(&launcher, &RuntimeLauncher::standardOutput, this, [&](const QString &s) { output += s; });
        connect(&launcher, &RuntimeLauncher::standardError, this, [&](const QString &s) { diagnostic += s; });
        QString error;
        QVERIFY2(launcher.recordBuild(f.request, f.result, &error), qPrintable(error));
        QVERIFY(!launcher.isRunning());
        QVERIFY2(launcher.start(&error), qPrintable(error));
        QVERIFY(launcher.isRunning());
        QVERIFY(!launcher.start());
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 10000);
        QVERIFY(!launcher.isRunning());
        QCOMPARE(done.first().at(0).toInt(), 0);
        QVERIFY(!done.first().at(1).toBool());
        QVERIFY(!done.first().at(2).toBool());
        QVERIFY(done.first().at(3).toString().isEmpty());
        QCOMPARE(output, "helper out");
        QCOMPARE(diagnostic, "helper err");
        QCOMPARE(qgetenv("BLUEPRINT_AI_API_KEY"), QByteArray("launcher-test-only"));
        QCOMPARE(qgetenv("BLUEPRINT_TEST_KEY_ALIAS"), QByteArray("launcher-test-only"));

        QVERIFY(writeFile(f.request.buildDirectory + "/fail.flag", {}));
        QVERIFY(launcher.start());
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 10000);
        QCOMPARE(done.last().at(0).toInt(), 17);
        QVERIFY(!done.last().at(1).toBool());
        QVERIFY(!done.last().at(2).toBool());
    }

    void missingLibrariesSayWhatToAdd()
    {
#ifdef Q_OS_WIN
        Fixture f;
        QVERIFY(f.prepare());
        // Hide Qt from the helper, without a system dialog that waits for a click.
        const auto mode = SetErrorMode(SEM_FAILCRITICALERRORS);
        const QByteArray path = qgetenv("PATH");
        const auto restore = qScopeGuard([&] { SetErrorMode(mode); qputenv("PATH", path); });
        QVERIFY(qputenv("PATH", qgetenv("SystemRoot") + "\\System32"));
        RuntimeLauncher launcher;
        QSignalSpy done(&launcher, &RuntimeLauncher::finished);
        QVERIFY(launcher.recordBuild(f.request, f.result));
        QVERIFY(launcher.start());
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 10000);
        QCOMPARE(quint32(done.first().at(0).toInt()), 0xC0000135u);
        QVERIFY(!done.first().at(2).toBool());
        QVERIFY(done.first().at(3).toString().contains("PATH"));
#else
        QSKIP("Windows-only exit codes");
#endif
    }

    void multiConfigRequiresCachedConfiguration()
    {
        Fixture f;
        QVERIFY(f.prepare());
        f.request.buildArguments = {"--config", "Debug", "--target", "generated_app"};
        const QByteArray multi = f.contents + "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release\n";
        QVERIFY(writeFile(f.cache, multi));
        QVERIFY(QDir().mkpath(f.request.buildDirectory + "/Debug"));
        QVERIFY(QFile::rename(f.binary, f.request.buildDirectory + "/Debug/" + appName));
        RuntimeLauncher launcher;
        QString error;
        QVERIFY2(launcher.recordBuild(f.request, f.result, &error), qPrintable(error));
        QCOMPARE(launcher.executablePath(), f.request.buildDirectory + "/Debug/" + appName);
        QCOMPARE(launcher.buildConfiguration(), QStringLiteral("Debug"));
        QVERIFY(!launcher.requiresSingleConfigBuild());

        auto noConfig = f.request;
        noConfig.buildArguments.clear();
        QVERIFY(!launcher.recordBuild(noConfig, f.result, &error));
        QVERIFY(error.contains("Ninja"));
        QVERIFY(launcher.requiresSingleConfigBuild());

        auto notMember = f.request;
        notMember.buildArguments = {"--config", "RelWithDebInfo", "--target", "generated_app"};
        QVERIFY(!launcher.recordBuild(notMember, f.result, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!launcher.requiresSingleConfigBuild());
        QCOMPARE(launcher.unavailableReason(), error);

        auto release = f.request;
        release.buildArguments = {"--config", "Release", "--target", "generated_app"};
        QVERIFY(!launcher.recordBuild(release, f.result, &error));
        QVERIFY(error.contains("Could not verify generated_app"));

        auto badConfig = f.request;
        badConfig.buildArguments = {"--config", "..", "--target", "generated_app"};
        QVERIFY(!launcher.recordBuild(badConfig, f.result));

        QVERIFY(writeFile(f.cache, f.contents));
        QVERIFY(QFile::rename(f.request.buildDirectory + "/Debug/" + appName, f.binary));
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(!error.isEmpty() && !launcher.requiresSingleConfigBuild());

        QVERIFY(writeFile(f.cache, multi));
        QVERIFY(QDir().mkpath(f.request.buildDirectory + "/Debug"));
        QVERIFY(QFile::rename(f.binary, f.request.buildDirectory + "/Debug/" + appName));
        QVERIFY2(launcher.recordBuild(f.request, f.result, &error), qPrintable(error));
        QSignalSpy done(&launcher, &RuntimeLauncher::finished);
        QVERIFY(launcher.start(&error));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 10000);
        QCOMPARE(done.first().at(0).toInt(), 0);
    }

    void trustedQtKitSuppliesRuntimeEnvironment()
    {
#ifdef RUNTIME_LAUNCHER_QT6_DIR
        Fixture f;
        QVERIFY(f.prepare());
        QVERIFY(writeFile(f.cache, f.contents
            + "Qt6_DIR:PATH=" RUNTIME_LAUNCHER_QT6_DIR "\n"
              "CMAKE_CXX_COMPILER:FILEPATH=" RUNTIME_LAUNCHER_CXX_COMPILER "\n"));
        RuntimeLauncher launcher;
        QString error;
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(error.contains("Qt6"));
        QVERIFY(!launcher.requiresSingleConfigBuild());
        QCOMPARE(launcher.unavailableReason(), error);
        QVERIFY(launcher.executablePath().isEmpty());

        launcher.setTrustedEnvironment({}, QStringLiteral("C:/Qt/not-a-kit"));
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(!error.isEmpty());

        // A cached CMAKE_CXX_COMPILER directory is not trusted on its own.
        launcher.setTrustedEnvironment({}, QStringLiteral(RUNTIME_LAUNCHER_QT_KIT_ROOT));
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY2(error.contains("MinGW"), qPrintable(error));
        QVERIFY(launcher.executablePath().isEmpty());

        BuildEnvironmentSnapshot trusted;
        MinGWToolchainInfo compiler;
        compiler.valid = true;
        compiler.binDir = QFileInfo(QStringLiteral(RUNTIME_LAUNCHER_CXX_COMPILER)).absolutePath();
        compiler.gxxPath = QStringLiteral(RUNTIME_LAUNCHER_CXX_COMPILER);
        trusted.mingwToolchains = {compiler};
        launcher.setTrustedEnvironment(trusted, QStringLiteral(RUNTIME_LAUNCHER_QT_KIT_ROOT));
        QVERIFY2(launcher.recordBuild(f.request, f.result, &error), qPrintable(error));
        QVERIFY(launcher.hasRuntimeEnvironment());
        QVERIFY(launcher.trustedQtKit().has_value());
        QVERIFY(!launcher.trustedQtKit()->pluginsDir.isEmpty());
        QSignalSpy done(&launcher, &RuntimeLauncher::finished);
        QVERIFY(launcher.start(&error));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 10000);
        QCOMPARE(done.first().at(0).toInt(), 0);

        launcher.setTrustedEnvironment({}, {});
        QVERIFY(!launcher.recordBuild(f.request, f.result, &error));
        QVERIFY(!error.isEmpty());
#else
        QSKIP("Qt kit paths are not configured for this test target");
#endif
    }

    void stopRemainsAvailableAfterInvalidation()
    {
        Fixture f;
        QVERIFY(f.prepare());
        QVERIFY(writeFile(f.request.buildDirectory + "/wait.flag", {}));
        RuntimeLauncher launcher;
        QSignalSpy done(&launcher, &RuntimeLauncher::finished);
        QSignalSpy output(&launcher, &RuntimeLauncher::standardOutput);
        QVERIFY(launcher.recordBuild(f.request, f.result));
        QVERIFY(launcher.start());
        QTRY_VERIFY_WITH_TIMEOUT(!output.isEmpty(), 10000);
        launcher.invalidate();
        QVERIFY(launcher.isRunning());
        launcher.stop();
        launcher.stop();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 5000);
        QVERIFY(done.first().at(2).toBool());
        QVERIFY(!done.first().at(1).toBool());
        QVERIFY(!launcher.isRunning());
        QVERIFY(!launcher.start());
    }
};

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    if (QFileInfo(application.applicationFilePath()).fileName() == appName)
        return runHelper();
    RuntimeLauncherTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_runtime_launcher.moc"
