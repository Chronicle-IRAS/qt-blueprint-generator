#include "editor_fixture.h"
#include <QAction>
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
