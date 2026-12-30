#include "app/generation_progress_widget.h"
#include "app/main_window.h"
#include "editor_fixture.h"
#include "generation/project_scaffolder.h"
#include "workspace/build_service.h"
#include "workspace/runtime_launcher.h"

#include <QAction>
#include <QDirIterator>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QTabBar>
#include <QToolButton>
#include <QtTest>

namespace {

enum Tab { Problems, Output, Generation, Build, Run, Folders };

QMap<QString, QByteArray> snapshot(const QString &folder)
{
    QMap<QString, QByteArray> files;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto path = it.next();
        files.insert(QDir(folder).relativeFilePath(path), EditorFixture::read(path));
    }
    return files;
}

bool write(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(bytes) == bytes.size();
}

} // namespace

class P2GOutputTest final : public QObject
{
    Q_OBJECT

    QTemporaryDir settings;

private slots:
    void initTestCase()
    {
        QVERIFY(settings.isValid());
        QCoreApplication::setOrganizationName("BlueprintTests");
        QCoreApplication::setApplicationName("P2GOutput");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    }

    void init() { QSettings().clear(); }

    void resizeFoldAndRestore()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        int height = 0;
        {
            MainWindow window;
            window.resize(1180, 780);
            window.show();
            QVERIFY(EditorFixture::install(window, project.path()));
            auto *dock = window.findChild<QDockWidget *>("buildExportDock");
            auto *tabs = window.findChild<QTabBar *>("p2gOutputTabs");
            auto *toggle = window.findChild<QToolButton *>("p2gOutputToggle");
            auto *form = window.findChild<QScrollArea *>("buildFormScrollArea");
            auto *log = window.findChild<QPlainTextEdit *>("buildLog");
            auto *detail = window.findChild<QLabel *>("p2gOutputDetail");
            QVERIFY(dock && tabs && toggle && form && log && detail);
            QTRY_VERIFY(tabs->isVisible() && toggle->isVisible() && !dock->isVisible());
            QTest::mouseClick(tabs, Qt::LeftButton, {}, tabs->tabRect(Folders).center());
            QTRY_VERIFY(form->isVisible() && log->isVisible());
            QTRY_VERIFY(detail->toolTip().contains(QDir::toNativeSeparators(project.path())));
            auto *root = window.findChild<QLineEdit *>("p2gProjectPath");
            QVERIFY(root && root->isReadOnly());
            QCOMPARE(QDir::fromNativeSeparators(root->text()), project.path());
            const int initial = dock->height();
            const int logHeight = log->viewport()->height();
            const int formHeight = form->viewport()->height();
            window.resizeDocks({dock}, {initial + 96}, Qt::Vertical);
            QTRY_VERIFY(form->viewport()->height() > formHeight + 50);
            QTRY_VERIFY(log->viewport()->height() > logHeight + 50);
            height = dock->height();
            QTest::mouseClick(toggle, Qt::LeftButton);
            QTRY_VERIFY(!dock->isVisible() && toggle->isVisible());
            QTest::mouseClick(tabs, Qt::LeftButton, {}, tabs->tabRect(Folders).center());
            QTRY_VERIFY(dock->isVisible() && form->isVisible());
            QTRY_VERIFY(qAbs(dock->height() - height) <= 4);
            QVERIFY(window.close());
        }
        MainWindow restored;
        restored.resize(1180, 780);
        restored.show();
        QVERIFY(EditorFixture::open(restored, project.path()));
        auto *dock = restored.findChild<QDockWidget *>("buildExportDock");
        auto *tabs = restored.findChild<QTabBar *>("p2gOutputTabs");
        QTRY_VERIFY(dock->isVisible());
        QCOMPARE(tabs->currentIndex(), int(Folders));
        QTRY_VERIFY(qAbs(dock->height() - height) <= 4);
        const QString english = tabs->tabText(Folders);
        QVERIFY(restored.setLanguage("zh_CN"));
        QTRY_VERIFY(tabs->tabText(Folders) != english);
        restored.setTheme(EditorTheme::Theme::Dark);
        restored.resize(960, 640);
        QTRY_VERIFY(tabs->isVisible() && restored.height() <= 640);
        QVERIFY(restored.findChild<QToolButton *>("p2gOutputToggle")->isVisible());
    }

    void resetRestoresDefaultPanelOnNextLaunch()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        QSettings settings;
        settings.setValue("ui/p2gOutputExpanded", true);
        settings.setValue("ui/p2gOutputTab", int(Build));
        settings.setValue("ui/p2gOutputHeight", 350);
        settings.setValue("ui/buildFormWidthPercent", 30);
        {
            MainWindow window;
            window.show();
            QVERIFY(EditorFixture::install(window, project.path()));
            auto *detail = window.findChild<QLabel *>("p2gOutputDetail");
            auto *status = window.findChild<QLabel *>("generationStatus");
            auto *field = window.findChild<QLineEdit *>("buildDirectoryEdit");
            auto *dock = window.findChild<QDockWidget *>("buildExportDock");
            auto *tabs = window.findChild<QTabBar *>("p2gOutputTabs");
            QVERIFY(detail && status && field && tabs && dock);
            QTRY_VERIFY(dock->isVisible() && tabs->currentIndex() == int(Build));
            const auto path = project.filePath(QStringLiteral("component/").repeated(19) + "new-build");
            const auto native = QDir::toNativeSeparators(path);
            field->setText(path);
            QCOMPARE(detail->toolTip(), native);
            QCOMPARE(detail->accessibleName(), native);
            const auto expected = [detail](const QString &value, Qt::TextElideMode mode) {
                const auto width = detail->contentsRect().width() - 2 * detail->margin();
                return detail->fontMetrics().elidedText(value, mode, width);
            };
            window.resize(930, 680);
            QTRY_COMPARE(detail->text(), expected(native, Qt::ElideMiddle));
            QVERIFY(detail->text() != native);
            const int compact = detail->width();
            window.resize(1180, 760);
            QTRY_VERIFY(detail->width() > compact);
            QTRY_COMPARE(detail->text(), expected(native, Qt::ElideMiddle));
            window.findChild<QAction *>("resetLayoutAction")->trigger();
            QTRY_VERIFY(!dock->isVisible());
            QCOMPARE(tabs->currentIndex(), int(Output));
            QTRY_COMPARE(detail->text(), expected(status->text(), Qt::ElideRight));
            QCOMPARE(detail->toolTip(), status->toolTip().isEmpty() ? status->text() : status->toolTip());
            QVERIFY(window.close());
        }
        QVERIFY(!settings.contains("ui/buildFormWidthPercent"));
        QCOMPARE(settings.value("ui/p2gOutputHeight").toInt(), 0);
        MainWindow restored;
        restored.show();
        QVERIFY(EditorFixture::open(restored, project.path()));
        QCOMPARE(restored.findChild<QTabBar *>("p2gOutputTabs")->currentIndex(), int(Output));
        QVERIFY(!restored.findChild<QDockWidget *>("buildExportDock")->isVisible());
    }

    void closingFloatingDockPersistsFoldedState()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        {
            MainWindow window;
            window.show();
            QVERIFY(EditorFixture::install(window, project.path()));
            auto *dock = window.findChild<QDockWidget *>("buildExportDock");
            auto *tabs = window.findChild<QTabBar *>("p2gOutputTabs");
            auto *bar = window.findChild<QWidget *>("p2gOutputBar");
            auto *form = window.findChild<QScrollArea *>("buildFormScrollArea");
            QVERIFY(dock && tabs && bar && form);
            tabs->setCurrentIndex(Folders);
            QTRY_VERIFY(dock->isVisible());
            QTRY_COMPARE(dock->titleBarWidget(), bar);
            dock->setFloating(true);
            QTRY_VERIFY(dock->isFloating() && dock->isVisible());
            QTRY_VERIFY(!dock->titleBarWidget() && tabs->isVisible() && !dock->isAncestorOf(tabs));
            QVERIFY(dock->isVisible() && form->isVisible());
            QTest::mouseClick(tabs, Qt::LeftButton, {}, tabs->tabRect(Output).center());
            QTRY_VERIFY(dock->isVisible() && !form->isVisible());
            dock->setFloating(false);
            QTRY_VERIFY(!dock->isFloating() && dock->isVisible() && dock->titleBarWidget() == bar);
            tabs->setCurrentIndex(Folders);
            QTRY_VERIFY(tabs->isVisible() && form->isVisible());
            dock->setFloating(true);
            QTRY_VERIFY(dock->isFloating() && dock->isVisible() && !dock->titleBarWidget());
            QVERIFY(tabs->isVisible() && !dock->isAncestorOf(tabs));
            QVERIFY(dock->close());
            QTRY_VERIFY(dock->isHidden() && tabs->isVisible());
            QVERIFY(window.close());
        }
        QVERIFY(!QSettings().value("ui/p2gOutputExpanded", true).toBool());
        MainWindow reopened;
        reopened.show();
        QVERIFY(EditorFixture::open(reopened, project.path()));
        QCOMPARE(reopened.findChild<QTabBar *>("p2gOutputTabs")->currentIndex(), int(Folders));
        QVERIFY(!reopened.findChild<QDockWidget *>("buildExportDock")->isVisible());
        auto *toggle = reopened.findChild<QToolButton *>("p2gOutputToggle");
        QVERIFY(toggle);
        QTRY_VERIFY(toggle->isVisible());
        QTest::mouseClick(toggle, Qt::LeftButton);
        QTRY_VERIFY(reopened.findChild<QScrollArea *>("buildFormScrollArea")->isVisible());
    }

    void phasesAndLogSelectionFollowTheController()
    {
        QTemporaryDir project;
        MainWindow window;
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        auto *controller = window.findChild<GenerationController *>();
        auto *progress = window.findChild<GenerationProgressWidget *>();
        auto *tabs = window.findChild<QTabBar *>("p2gOutputTabs");
        auto *dock = window.findChild<QDockWidget *>("buildExportDock");
        auto *log = window.findChild<QPlainTextEdit *>("buildLog");
        auto *service = window.findChild<BuildService *>();
        QVERIFY(controller && progress && tabs && dock && log && service);
        emit controller->phaseChanged(GenerationController::Phase::Waiting, "compute", "test");
        QTRY_VERIFY(progress->isVisible());
        QCOMPARE(tabs->currentIndex(), int(Generation));
        QCOMPARE(progress->state().phase, GenerationController::Phase::Waiting);
        auto *timeline = window.findChild<QPlainTextEdit *>("p2gGenerationLog");
        QVERIFY(timeline && timeline->isVisible() && timeline->toPlainText().contains("compute"));
        window.findChild<QToolButton *>("p2gOutputToggle")->click();
        emit controller->phaseChanged(GenerationController::Phase::Parsing, "compute", "test");
        QVERIFY(!dock->isVisible());
        tabs->setCurrentIndex(Output);
        emit controller->phaseChanged(GenerationController::Phase::Completed, "compute", "test");
        QTRY_VERIFY(log->isVisible());
        QCOMPARE(tabs->currentIndex(), int(Output));
        emit service->standardOutput(BuildStage::Configure, QStringLiteral("configure\n").repeated(80));
        auto cursor = log->textCursor();
        cursor.movePosition(QTextCursor::Start);
        cursor.movePosition(QTextCursor::EndOfLine, QTextCursor::KeepAnchor);
        log->setTextCursor(cursor);
        log->verticalScrollBar()->setValue(0);
        emit service->standardOutput(BuildStage::Build, "new output\n");
        QCOMPARE(log->textCursor().selectedText(), QStringLiteral("configure"));
        QCOMPARE(log->verticalScrollBar()->value(), 0);
        QVERIFY(log->toPlainText().endsWith("new output\n"));
        tabs->setCurrentIndex(Run);
        QVERIFY(!window.findChild<QAction *>("runGeneratedAction")->isEnabled());
        QVERIFY(!service->isRunning());
        auto *runtime = window.findChild<RuntimeLauncher *>();
        auto *runLog = window.findChild<QPlainTextEdit *>("p2gRunLog");
        QVERIFY(runtime && runLog && runLog->isVisible());
        emit runtime->standardOutput("running\n");
        QCOMPARE(runLog->toPlainText(), QStringLiteral("running\n"));
        QVERIFY(log->toPlainText().endsWith("running\n"));

        // A late process result belongs to the covered project, never Home.
        auto *home = window.findChild<QAction *>("homeAction");
        auto *resume = window.findChild<QPushButton *>("homeReturn");
        QVERIFY(home && resume);
        window.findChild<QToolButton *>("p2gOutputToggle")->click();
        home->trigger();
        QTRY_VERIFY(resume->isVisible());
        BuildResult failed;
        failed.error = "late build result";
        emit service->finished(failed);
        QVERIFY(!dock->isVisible());
        resume->click();
        QTRY_VERIFY(dock->isVisible() && log->isVisible());
        QVERIFY(log->toPlainText().contains(failed.error));
    }

    void cacheConflictChangesOnlyBuildFolder()
    {
        QTemporaryDir project, parent;
        QVERIFY(project.isValid() && parent.isValid());
        const auto plan = EditorFixture::runtimePlan();
        QVERIFY(plan);
        int providerRequests = 0;
        MainWindow window([&](const AiProviderSettings &, QObject *) -> IAiClient * {
            ++providerRequests;
            return nullptr;
        });
        window.show();
        QVERIFY(EditorFixture::install(window, project.path()));
        QVERIFY(window.createOutputFolders(parent.path()));
        auto *workspace = window.findChild<QLineEdit *>("workspacePathEdit");
        auto *build = window.findChild<QLineEdit *>("buildDirectoryEdit");
        auto *target = window.findChild<QLineEdit *>("exportTargetEdit");
        auto *button = window.findChild<QPushButton *>("buildProjectButton");
        auto *tabs = window.findChild<QTabBar *>("p2gOutputTabs");
        auto *issues = window.findChild<QPlainTextEdit *>("p2gProblemsLog");
        auto *service = window.findChild<BuildService *>();
        QVERIFY(workspace && build && target && button && tabs && issues && service);
        const auto originalWorkspace = workspace->text();
        const auto originalBuild = build->text();
        const auto originalTarget = target->text();
        QVERIFY(ProjectScaffolder::createRuntime(plan->document, originalWorkspace));
        QVERIFY(write(QDir(originalWorkspace).filePath("local-note.txt"), "keep"));
        const auto before = snapshot(originalWorkspace);
        QVERIFY(before.contains("generation-manifest.json"));
        const auto cachePath = QDir(originalBuild).filePath("CMakeCache.txt");
        const QByteArray cache = "CMAKE_GENERATOR:INTERNAL=Ninja\nCMAKE_HOME_DIRECTORY:INTERNAL="
            + parent.filePath("different-source").toUtf8() + '\n';
        QVERIFY(write(cachePath, cache));

        // A local, inert process exercises both BuildService stages on retry.
#ifdef Q_OS_WIN
        const auto cmake = parent.filePath("local-cmake.cmd");
        QVERIFY(write(cmake, "@echo off\r\nexit /b 0\r\n"));
#else
        const auto cmake = parent.filePath("local-cmake.sh");
        QVERIFY(write(cmake, "#!/bin/sh\nexit 0\n"));
        QVERIFY(QFile::setPermissions(cmake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
#endif
        window.setBuildToolConfiguration(cmake, {});
        QSignalSpy finished(service, &BuildService::finished);
        tabs->setCurrentIndex(Build);
        QVERIFY(button->isEnabled());
        button->click();
        auto *recovery = window.findChild<QMessageBox *>("buildRecoveryDialog");
        QVERIFY(recovery && recovery->isVisible());
        QVERIFY(!service->isRunning() && finished.isEmpty());
        QCOMPARE(recovery->defaultButton(), recovery->button(QMessageBox::Cancel));
        QCOMPARE(build->text(), originalBuild);
        QCOMPARE(snapshot(originalWorkspace), before);
        auto *fresh = recovery->findChild<QPushButton *>("useRecommendedBuildDirectory");
        QVERIFY(fresh);
        const QPointer<QMessageBox> cancelled = recovery;
        recovery->reject();
        QTRY_VERIFY(cancelled.isNull());
        tabs->setCurrentIndex(Problems);
        QTRY_VERIFY(issues->isVisible() && issues->toPlainText().contains("CMakeCache.txt"));
        tabs->setCurrentIndex(Folders);
        button->click();
        recovery = window.findChild<QMessageBox *>("buildRecoveryDialog");
        QVERIFY(recovery && recovery->isVisible());
        fresh = recovery->findChild<QPushButton *>("useRecommendedBuildDirectory");
        QVERIFY(fresh);
        fresh->click();
        QVERIFY(build->text() != originalBuild);
        QVERIFY(!QFileInfo::exists(build->text()));
        QCOMPARE(workspace->text(), originalWorkspace);
        QCOMPARE(target->text(), originalTarget);
        QVERIFY(finished.isEmpty());
        QVERIFY(!issues->toPlainText().contains("CMakeCache.txt"));
        button->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);
        const auto result = qvariant_cast<BuildResult>(finished.first().first());
        QVERIFY2(result.success && result.configureStarted && result.buildStarted, qPrintable(result.error));
        QCOMPARE(EditorFixture::read(cachePath), cache);
        QCOMPARE(snapshot(originalWorkspace), before);
        QCOMPARE(workspace->text(), originalWorkspace);
        QCOMPARE(target->text(), originalTarget);
        QCOMPARE(providerRequests, 0);
    }
};

QTEST_MAIN(P2GOutputTest)
#include "tst_p2g_output.moc"
