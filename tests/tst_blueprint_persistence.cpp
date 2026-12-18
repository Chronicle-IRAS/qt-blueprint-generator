#include "editor_fixture.h"
#include "app/candidate_review_dialog.h"
#include "app/editor_example.h"
#include <QAction>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QToolBar>

class BlueprintPersistenceTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("BlueprintPersistenceTests"));
        QCoreApplication::setApplicationName(QStringLiteral("Persistence"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }
    void init() { QSettings().clear(); }
    void startupAndGlobalShortcuts()
    {
        MainWindow w;
        w.show();
        QVERIFY(!w.isV2Mode());
        QVERIFY(w.v2View() && w.v2View()->isVisible());
        QVERIFY(w.projectDirectory().isEmpty());
        QVERIFY(!w.isModified());
        const auto actions = w.findChildren<QAction *>();
        const QMap<QString, QKeySequence> bindings{
            {"newV2ProjectAction", QKeySequence("Ctrl+N")},
            {"openV2ProjectAction", QKeySequence("Ctrl+O")},
            {"saveProjectAction", QKeySequence("Ctrl+S")},
            {"saveProjectAsAction", QKeySequence("Ctrl+Shift+S")},
            {"menuUndoAction", QKeySequence("Ctrl+Z")},
            {"menuRedoAction", QKeySequence("Ctrl+Y")}};
        for (auto it = bindings.cbegin(); it != bindings.cend(); ++it) {
            auto *action = w.findChild<QAction *>(it.key());
            QVERIFY2(action, qPrintable(it.key()));
            QVERIFY(action->shortcuts().contains(it.value()));
            for (auto *other : actions)
                if (other != action && other->shortcutContext() == Qt::WindowShortcut)
                    QVERIFY2(!other->shortcuts().contains(it.value()), qPrintable(other->objectName()));
        }
        for (auto id : {"generateLegacyModuleAction", "returnSchema1Action", "newProjectAction", "openProjectAction"})
            QVERIFY(!w.findChild<QAction *>(id));
        QVERIFY(!w.findChild<QAction *>("saveProjectAction")->isEnabled());
        QVERIFY(!w.findChild<QAction *>("saveProjectAsAction")->isEnabled());
    }

    void welcomeAndBuildOptions()
    {
        MainWindow w;
        w.show();
        auto *example = w.findChild<QPushButton *>("tryExampleButton");
        QVERIFY(example && example->isVisible());
        for (auto id : {"newV2ProjectAction", "openV2ProjectAction"}) {
            auto *button = w.findChild<QPushButton *>(QString::fromLatin1(id) + "Button");
            QVERIFY(button && button->isVisible() && button->isEnabled());
            QCOMPARE(button->text(), w.findChild<QAction *>(id)->text());
        }
        QVERIFY(w.setLanguage("en"));
        const auto english = example->text();
        QVERIFY(w.setLanguage("zh_CN"));
        QVERIFY(!example->text().isEmpty() && example->text() != english);
        auto *advanced = w.findChild<QPushButton *>("advancedBuildButton");
        auto *cmake = w.findChild<QLineEdit *>("cmakeExecutableEdit");
        auto *args = w.findChild<QLineEdit *>("cmakeConfigureArgumentsEdit");
        QVERIFY(advanced && cmake && args);
        QVERIFY(cmake->isHidden() && args->isHidden());
        advanced->click();
        QVERIFY(!cmake->isHidden() && !args->isHidden());
        args->setText("-DCMAKE_BUILD_TYPE=Debug");
        advanced->click();
        QVERIFY(cmake->isHidden() && args->isHidden());
        QCOMPARE(args->text(), "-DCMAKE_BUILD_TYPE=Debug");
    }

    void offlineExampleRequiresExplicitReview()
    {
        QTemporaryDir parent;
        QVERIFY(parent.isValid());
        int providerCalls = 0;
        MainWindow w([&](const AiProviderSettings &, QObject *) -> IAiClient * {
            ++providerCalls;
            return nullptr;
        });
        w.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
        w.show();
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        QSignalSpy compiled(&w, &MainWindow::v2CompileFinished);
        w.openOfflineExample(parent.path());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
        QVERIFY(loaded.first().first().toBool());
        QTRY_COMPARE_WITH_TIMEOUT(compiled.size(), 1, 30000);
        QVERIFY2(compiled.first().first().toBool(), qPrintable(w.v2CompileError()));
        QVERIFY(!w.findChild<QWidget *>("welcomePanel")->isVisible());
        const QDir root(QFileInfo(w.projectDirectory()).absolutePath());
        QCOMPARE(QFileInfo(root.path()).absolutePath(), parent.path());
        QCOMPARE(EditorFixture::read(root.filePath("project/blueprint.json")),
                 EditorFixture::read(EditorFixture::path("blueprint.json")));
        QCOMPARE(w.findChild<QLineEdit *>("workspacePathEdit")->text(), root.filePath("workspace"));
        QCOMPARE(w.findChild<QLineEdit *>("buildDirectoryEdit")->text(), root.filePath("build"));
        QCOMPARE(w.findChild<QLineEdit *>("exportTargetEdit")->text(), root.filePath("export"));
        QString error;
        QVERIFY(!EditorExample::create(root.filePath("project"), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(EditorFixture::selectNode(w, 1));
        QVERIFY(!w.findChild<QAction *>("generateSelectedNodeAction")->isEnabled());
        for (auto name : {QStringLiteral("Compute"), QStringLiteral("Result")}) {
            const QString id = name.toLower();
            const auto file = root.filePath("workspace/generated-project/src/modules/%1/implementation/%1.cpp").arg(id);
            QVERIFY(!QFileInfo::exists(file));
            auto *button = w.findChild<QPushButton *>("reviewExample" + name);
            QVERIFY2(button && button->isVisible() && button->isEnabled(),
                     qPrintable(w.findChild<QLabel *>("v2OperationStatus")->text()));
            button->click();
            auto *dialog = w.findChild<CandidateReviewDialog *>();
            QVERIFY(dialog);
            QVERIFY(dialog->findChild<QWidget *>("reviewCommentsPanel")->isHidden());
            auto *files = dialog->findChild<QListWidget *>("candidateFiles");
            auto *accept = dialog->findChild<QPushButton *>("acceptCandidateButton");
            QVERIFY(files && accept);
            QCOMPARE(files->count(), 1);
            files->setCurrentRow(0);
            QVERIFY(accept->isEnabled());
            QVERIFY(!QFileInfo::exists(file));
            accept->click();
            dialog->reject();
            QTRY_VERIFY(!w.findChild<CandidateReviewDialog *>());
            QCOMPARE(EditorFixture::read(file), EditorFixture::read(EditorFixture::path("candidates/%1.cpp").arg(id)));
        }
        QCOMPARE(providerCalls, 0);
        QVERIFY(!w.isModified());
    }

    void legacyFilesCannotBeReplaced()
    {
        QTemporaryDir project, old;
        const QByteArray raw = R"({"schemaVersion":1,"projectId":"old","projectName":"Legacy","target":"qt6-widgets-cpp17-cmake","nodes":[],"edges":[]})";
        QFile file(old.filePath("blueprint.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(raw), raw.size());
        file.close();
        QFile layout(old.filePath("layout.json"));
        QVERIFY(layout.open(QIODevice::WriteOnly));
        QCOMPARE(layout.write("saved-layout"), 12);
        layout.close();
        MainWindow w;
        QVERIFY(EditorFixture::install(w, project.path()));
        const auto initial = w.v2AcceptedSourceText();
        QSignalSpy loaded(&w, &MainWindow::v2LoadFinished);
        w.openV2Project(old.path());
        QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 30000);
        QVERIFY(!loaded.first().first().toBool());
        QCOMPARE(w.v2AcceptedSourceText(), initial);
        QVERIFY(EditorFixture::removeEdge(w));
        const auto draft = w.v2AcceptedSourceText();
        QSignalSpy saved(&w, &MainWindow::v2SaveAsFinished);
        QVERIFY(w.saveProjectAs(old.path()));
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
        QVERIFY(!saved.first().first().toBool());
        QCOMPARE(w.v2AcceptedSourceText(), draft);
        QVERIFY(w.canUndoV2());
        QCOMPARE(EditorFixture::read(file.fileName()), raw);
        QCOMPARE(EditorFixture::read(layout.fileName()), QByteArray("saved-layout"));
    }

    void keyboardUndoRedoSaveReopen()
    {
        QTemporaryDir project;
        MainWindow w;
        w.show();
        QVERIFY(EditorFixture::install(w, project.path()));
        const auto initial = w.v2AcceptedSourceText();
        QVERIFY(EditorFixture::removeEdge(w));
        const auto draft = w.v2AcceptedSourceText();
        QVERIFY(initial != draft);
        auto *canvas = w.v2View()->graphicsView();
        w.activateWindow();
        canvas->setFocus();
        QApplication::processEvents();
        QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.v2AcceptedSourceText(), initial);
        QTest::keyClick(canvas, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(w.v2AcceptedSourceText(), draft);
        QSignalSpy saved(&w, &MainWindow::v2SaveFinished);
        QTest::keyClick(canvas, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 30000);
        QVERIFY(saved.first().first().toBool());
        QVERIFY(!w.canUndoV2());
        QVERIFY(w.close());
        MainWindow next;
        next.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY));
        QSignalSpy opened(&next, &MainWindow::v2LoadFinished);
        next.openV2Project(project.path(), EditorFixture::path("trust.json"));
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 30000);
        QVERIFY(opened.first().first().toBool());
        QCOMPARE(next.v2AcceptedSourceText(), draft);
        QVERIFY(!next.isModified());
    }
private:
    QTemporaryDir m_settings;
};

QTEST_MAIN(BlueprintPersistenceTest)
#include "tst_blueprint_persistence.moc"
