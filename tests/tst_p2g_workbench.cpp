#include "app/p2g_workbench.h"
#include "ui/theme.h"

#include <QAction>
#include <QDialog>
#include <QGraphicsItem>
#include <QGraphicsView>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSplitter>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTranslator>
#include <QVBoxLayout>
#include <QtTest>

using Mode = P2GWorkbench::Mode;

class WorkbenchTest final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("QtBlueprintGeneratorTests");
        QCoreApplication::setApplicationName("WorkbenchTest");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_settings.path());
    }

    void init()
    {
        QSettings().clear();
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light);
    }

    void modesAndHomeKeepTheLiveProject()
    {
        QGraphicsScene scene(-2000, -2000, 4000, 4000);
        auto *item = scene.addRect(QRectF(100, 200, 120, 40));
        item->setFlag(QGraphicsItem::ItemIsSelectable);
        auto *canvas = new QGraphicsView(&scene);
        canvas->setResizeAnchor(QGraphicsView::AnchorViewCenter);
        auto *chat = new QPlainTextEdit;
        auto *properties = new QPlainTextEdit;
        auto *bar = new QLabel("Output");
        P2GWorkbench workbench(canvas, chat, properties);
        workbench.setOutputBar(bar);
        workbench.resize(1440, 760);
        workbench.show();
        QCoreApplication::processEvents();

        auto *header = workbench.findChild<QWidget *>("workbenchHeader");
        auto *chatMode = workbench.findChild<QToolButton *>("workbenchModeChat");
        auto *blueprintMode = workbench.findChild<QToolButton *>("workbenchModeBlueprint");
        auto *splitMode = workbench.findChild<QToolButton *>("workbenchModeSplit");
        QVERIFY(header && chatMode && blueprintMode && splitMode);
        QVERIFY(canvas->isVisible() && !chat->isVisible() && properties->isVisible());
        QCOMPARE(workbench.mode(), Mode::Blueprint);
        QVERIFY(blueprintMode->isChecked());

        QSignalSpy changed(&workbench, &P2GWorkbench::modeChanged);
        auto *canvasParent = canvas->parentWidget();
        canvas->scale(1.3, 1.3);
        canvas->centerOn(180, 210);
        item->setSelected(true);
        QTest::mouseClick(chatMode, Qt::LeftButton);
        QVERIFY(chat->isVisible() && !canvas->isVisible() && !properties->isVisible());
        QCOMPARE(workbench.focusWidget(), chat);
        QTest::keyClicks(chat, "Change the step to 35");
        QTest::mouseClick(splitMode, Qt::LeftButton);
        QVERIFY(canvas->isVisible() && chat->isVisible() && properties->isVisible());
        QVERIFY(workbench.isNavigationVisible() && bar->isVisible());
        workbench.setHomeVisible(true);
        QVERIFY(canvas->isVisible() && !chat->isVisible() && !properties->isVisible());
        QVERIFY(!workbench.isNavigationVisible() && !header->isVisible() && !bar->isVisible());
        workbench.setHomeVisible(false);
        QVERIFY(chat->isVisible() && properties->isVisible() && header->isVisible() && bar->isVisible());
        QCOMPARE(workbench.mode(), Mode::Split);
        QCOMPARE(chat->toPlainText(), "Change the step to 35");
        QVERIFY(chat->document()->isUndoAvailable());
        QTest::mouseClick(blueprintMode, Qt::LeftButton);
        QTest::mouseClick(blueprintMode, Qt::LeftButton);
        QCOMPARE(changed.size(), 3);
        QCOMPARE(canvas->parentWidget(), canvasParent);
        QVERIFY(item->isSelected());
        QCOMPARE(canvas->transform().m11(), 1.3);
        const auto center = canvas->mapToScene(canvas->viewport()->rect().center());
        QVERIFY(QLineF(center, QPointF(180, 210)).length() < 6.0);
    }

    void landingCanCoverAnOpenProjectWithoutResettingIt()
    {
        auto *canvas = new QGraphicsView;
        auto *chat = new QPlainTextEdit;
        P2GWorkbench workbench(canvas, chat, new QWidget);
        auto *landing = new QPlainTextEdit(canvas->viewport());
        auto *overlays = new QVBoxLayout(canvas->viewport());
        overlays->addWidget(landing);
        workbench.resize(1360, 720);
        workbench.setHomeVisible(true);
        workbench.show();
        QVERIFY(landing->isVisible() && canvas->isVisible());
        landing->hide();
        workbench.setHomeVisible(false);
        workbench.setMode(Mode::Split);
        chat->setPlainText("Keep the project draft");
        workbench.setHomeVisible(true, landing);
        QVERIFY(landing->isVisible() && !canvas->isVisible() && !chat->isVisible());
        QVERIFY(!workbench.isNavigationVisible() && !workbench.isPropertiesVisible());
        landing->setPlainText("Another idea");
        workbench.setHomeVisible(false);
        QVERIFY(!landing->isVisible() && canvas->isVisible() && chat->isVisible());
        QVERIFY(workbench.isNavigationVisible() && workbench.isPropertiesVisible());
        QCOMPARE(workbench.mode(), Mode::Split);
        QCOMPARE(chat->toPlainText(), "Keep the project draft");
        workbench.setHomeVisible(true, landing);
        QVERIFY(landing->isVisible());
        QCOMPARE(landing->toPlainText(), "Another idea");
    }

    void navigationUsesHostPermissionsAndRealPaths()
    {
        QAction create, open, history, settings, run, save, home, output;
        output.setCheckable(true);
        const P2GWorkbench::Actions actions{&create, &open, &history, &settings, &run, &save, &home, &output};
        P2GWorkbench workbench(new QWidget, new QWidget, new QWidget);
        workbench.setActions(actions);
        workbench.setActions(actions);
        const auto path = m_settings.filePath("A & B");
        workbench.setRecentProjects({"relative", path});
        workbench.resize(1360, 800);
        workbench.show();
        QCoreApplication::processEvents();
        const QList<QPair<QString, QAction *>> cases{
            {"workbenchHome", &home}, {"workbenchNewProject", &create}, {"workbenchOpenProject", &open},
            {"workbenchHistory", &history}, {"workbenchSettings", &settings}, {"workbenchSave", &save},
            {"workbenchRun", &run}, {"workbenchOutput", &output}
        };
        for (const auto &test : cases) {
            auto *button = workbench.findChild<QToolButton *>(test.first);
            QVERIFY2(button && button->isVisible(), qPrintable(test.first));
            QSignalSpy requested(test.second, &QAction::triggered);
            test.second->setEnabled(false);
            QVERIFY(!button->isEnabled());
            button->click();
            QCOMPARE(requested.size(), 0);
            test.second->setEnabled(true);
            button->click();
            QCOMPARE(requested.size(), 1);
            QCOMPARE(button->isChecked(), test.second->isChecked());
        }

        workbench.setNavigationVisible(false);
        auto *more = workbench.findChild<QToolButton *>("workbenchMore");
        auto *openButton = workbench.findChild<QToolButton *>("workbenchOpenProject");
        QVERIFY(more && openButton && !openButton->isVisible());
        QVERIFY(more->menu()->actions().contains(openButton->defaultAction()));
        QSignalSpy opened(&open, &QAction::triggered);
        openButton->defaultAction()->trigger();
        QCOMPARE(opened.size(), 1);
        workbench.setNavigationVisible(true);

        const auto recent = workbench.findChildren<QToolButton *>("workbenchRecentProject");
        QCOMPARE(recent.size(), 1);
        QSignalSpy openRecent(&workbench, &P2GWorkbench::recentProjectRequested);
        open.setEnabled(false);
        recent.first()->click();
        QCOMPARE(openRecent.size(), 0);
        open.setEnabled(true);
        recent.first()->click();
        QCOMPARE(openRecent.takeFirst().first().toString(), path);
        workbench.setRecentProjects({});
        QVERIFY(workbench.findChildren<QToolButton *>("workbenchRecentProject").isEmpty());

        QSignalSpy library(&workbench, &P2GWorkbench::nodeLibraryRequested);
        QSignalSpy templates(&workbench, &P2GWorkbench::templatesRequested);
        workbench.setMode(Mode::Chat);
        auto *nodeLibrary = workbench.findChild<QToolButton *>("workbenchNodeLibrary");
        auto *templateLibrary = workbench.findChild<QToolButton *>("workbenchTemplates");
        QVERIFY(nodeLibrary && templateLibrary);
        nodeLibrary->click();
        QCOMPARE(workbench.mode(), Mode::Blueprint);
        QCOMPARE(library.size(), 1);
        templateLibrary->click();
        QCOMPARE(templates.size(), 1);
    }

    void languageChangesReachTheActiveModesAndOverflowMenu()
    {
        QTranslator chinese;
        QVERIFY(chinese.load(":/i18n/BlueprintEditor_zh_CN.qm"));
        P2GWorkbench workbench(new QWidget, new QWidget, new QWidget);
        workbench.setMode(Mode::Split);
        workbench.resize(620, 480);
        workbench.show();
        auto *split = workbench.findChild<QToolButton *>("workbenchModeSplit");
        auto *more = workbench.findChild<QToolButton *>("workbenchMore");
        auto *library = workbench.findChild<QToolButton *>("workbenchNodeLibrary");
        QVERIFY(split && more && library && more->menu()->actions().contains(library->defaultAction()));
        QCOMPARE(split->accessibleName(), "Split");
        QVERIFY(QCoreApplication::installTranslator(&chinese));
        QTRY_COMPARE(split->accessibleName(), QStringLiteral("分屏"));
        QCOMPARE(more->toolTip(), QStringLiteral("更多操作"));
        QCOMPARE(library->defaultAction()->text(), QStringLiteral("节点库"));
        QVERIFY(QCoreApplication::removeTranslator(&chinese));
        QTRY_COMPARE(split->accessibleName(), "Split");
        QCOMPARE(library->defaultAction()->text(), "Node library");
        QVERIFY(split->isChecked() && workbench.mode() == Mode::Split);
    }

    void smallWindowsKeepControlsAndRestoreUserChoices()
    {
        {
            P2GWorkbench workbench(new QWidget, new QWidget, new QWidget);
            const QString name = "<img src='no'>" + QString(4096, 'W');
            workbench.setProjectName(name);
            workbench.resize(1450, 740);
            workbench.setMode(Mode::Split);
            workbench.show();
            QCoreApplication::processEvents();
            auto *splitter = workbench.findChild<QSplitter *>("workbenchSplitter");
            auto *navigation = workbench.findChild<QToolButton *>("workbenchToggleNavigation");
            auto *properties = workbench.findChild<QToolButton *>("workbenchToggleProperties");
            auto *more = workbench.findChild<QToolButton *>("workbenchMore");
            auto *title = workbench.findChild<QLabel *>("workbenchProjectName");
            QVERIFY(splitter && navigation && properties && more && title);
            QCOMPARE(title->textFormat(), Qt::PlainText);
            QCOMPARE(title->accessibleName(), name);
            QVERIFY(title->text().size() < name.size());
            QVERIFY(navigation->isChecked() && properties->isChecked());
            QCOMPARE(splitter->orientation(), Qt::Horizontal);
            workbench.resize(620, 520);
            QCoreApplication::processEvents();
            QCOMPARE(workbench.width(), 620);
            QVERIFY(!navigation->isChecked() && !properties->isChecked());
            QVERIFY(more->isVisible() && !more->menu()->isEmpty());
            QCOMPARE(splitter->orientation(), Qt::Vertical);
            properties->click();
            QVERIFY(workbench.isPropertiesVisible());
            navigation->click();
            QVERIFY(workbench.isNavigationVisible() && !workbench.isPropertiesVisible());
            workbench.resize(1450, 740);
            QVERIFY(workbench.isNavigationVisible() && workbench.isPropertiesVisible());
            navigation->click();
            properties->click();
            QVERIFY(!workbench.isNavigationVisible() && !workbench.isPropertiesVisible());
        }
        P2GWorkbench restored(new QWidget, new QWidget, new QWidget);
        restored.resize(1450, 740);
        restored.show();
        QCOMPARE(restored.mode(), Mode::Split);
        QVERIFY(!restored.isNavigationVisible() && !restored.isPropertiesVisible());
        restored.resetLayout();
        QCOMPARE(restored.mode(), Mode::Blueprint);
        QVERIFY(restored.isNavigationVisible() && restored.isPropertiesVisible());
    }

    void splitSizesSurviveModeChangesAndRestart()
    {
        int chatWidth = 0;
        int propertiesWidth = 0;
        {
            P2GWorkbench workbench(new QWidget, new QWidget, new QWidget);
            workbench.resize(1500, 780);
            workbench.setMode(Mode::Split);
            workbench.show();
            QCoreApplication::processEvents();
            auto *center = workbench.findChild<QSplitter *>("workbenchSplitter");
            auto *desk = workbench.findChild<QSplitter *>("workbenchDesk");
            QVERIFY(center && desk);
            const auto drag = [](QSplitter *splitter, int dx) {
                auto *handle = splitter->handle(1);
                QVERIFY(handle->isVisible());
                const auto grip = handle->rect().center();
                QTest::mousePress(handle, Qt::LeftButton, {}, grip);
                QTest::mouseMove(handle, grip + QPoint(dx, 0));
                QTest::mouseRelease(handle, Qt::LeftButton, {}, grip);
            };
            drag(desk, -380);
            QCOMPARE(center->orientation(), Qt::Vertical);
            drag(desk, 380);
            QCOMPARE(center->orientation(), Qt::Horizontal);
            for (auto *splitter : {desk, center}) {
                const auto before = splitter->sizes();
                drag(splitter, 71);
                QVERIFY(splitter->sizes().first() > before.first() + 50);
            }
            chatWidth = center->sizes().first();
            propertiesWidth = desk->sizes().last();
            workbench.setMode(Mode::Chat);
            workbench.setMode(Mode::Split);
            EditorTheme::setTheme(*qApp, EditorTheme::Theme::Dark);
            QCoreApplication::processEvents();
            QVERIFY(qAbs(center->sizes().first() - chatWidth) < 12);
            QVERIFY(qAbs(desk->sizes().last() - propertiesWidth) < 12);
        }
        P2GWorkbench restored(new QWidget, new QWidget, new QWidget);
        restored.resize(1500, 780);
        restored.show();
        QCoreApplication::processEvents();
        auto *center = restored.findChild<QSplitter *>("workbenchSplitter");
        auto *desk = restored.findChild<QSplitter *>("workbenchDesk");
        QVERIFY(center && desk);
        QVERIFY(qAbs(center->sizes().first() - chatWidth) < 12);
        QVERIFY(qAbs(desk->sizes().last() - propertiesWidth) < 12);
    }

    void returningFromReviewDoesNotDiscardThePendingReview()
    {
        auto *canvas = new QWidget;
        auto *chat = new QWidget;
        P2GWorkbench workbench(canvas, chat, new QWidget);
        workbench.resize(1280, 720);
        workbench.setMode(Mode::Split);
        workbench.show();

        auto *review = new QDialog(&workbench);
        review->setWindowFlags(Qt::Widget);
        auto *feedback = new QPlainTextEdit(review);
        feedback->setPlainText("Keep this change");
        workbench.showReview(review);
        QVERIFY(review->isVisible() && !canvas->isVisible());
        workbench.hide();
        workbench.show();
        QVERIFY(review->isVisible());
        workbench.showMinimized();
        QCoreApplication::processEvents();
        workbench.showNormal();
        workbench.setHomeVisible(false);
        QVERIFY(review->isVisible());
        workbench.showReview(nullptr);
        QVERIFY(!review->isVisible() && canvas->isVisible() && chat->isVisible());
        workbench.showReview(review);
        QCOMPARE(feedback->toPlainText(), "Keep this change");
        review->hide();
        QVERIFY(canvas->isVisible());
        workbench.showReview(review);
        delete review;
        QVERIFY(canvas->isVisible() && chat->isVisible());
        QPointer<QDialog> closeable = new QDialog(&workbench);
        closeable->setWindowFlags(Qt::Widget);
        closeable->setAttribute(Qt::WA_DeleteOnClose);
        workbench.showReview(closeable);
        closeable->accept();
        QTRY_VERIFY(closeable.isNull());
        QVERIFY(canvas->isVisible() && chat->isVisible());
        QCOMPARE(workbench.mode(), Mode::Split);
    }

private:
    QTemporaryDir m_settings;
};

QTEST_MAIN(WorkbenchTest)
#include "tst_p2g_workbench.moc"
