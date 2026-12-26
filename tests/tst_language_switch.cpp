#include <QtTest/QtTest>

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDockWidget>
#include <QFormLayout>
#include <QGraphicsView>
#include <QGroupBox>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStyleOptionGraphicsItem>
#include <QTemporaryDir>
#include <QTableWidget>
#include <QTimer>

#include "app/main_window.h"
#include "ui/theme.h"

class LanguageSwitchTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void switchesBetweenEnglishAndChineseAndPersistsChoice();
    void generationActionsFollowTheLanguageSwitch();
    void workspaceBrowseFollowsTheLanguageSwitch();
    void buildToolHintsFollowTheLanguageSwitch();
    void buildAndExportMessagesKeepTranslatedLineBreaks();

private:
    QTemporaryDir m_settingsDirectory;
};

void LanguageSwitchTest::initTestCase()
{
    QVERIFY(m_settingsDirectory.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("QtBlueprintGeneratorTests"));
    QCoreApplication::setApplicationName(QStringLiteral("LanguageSwitchTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       m_settingsDirectory.path());
    QSettings().clear();
}

void LanguageSwitchTest::cleanupTestCase()
{
    QSettings().clear();
}

void LanguageSwitchTest::buildAndExportMessagesKeepTranslatedLineBreaks()
{
    MainWindow window;
    QVERIFY(window.setLanguage(QStringLiteral("zh_CN")));
    for (const char *source : {
             "Choose an export directory outside the build directory.\n",
             "Cannot start CMake. Check the CMake executable in Advanced settings. Install CMake 3.22 or later and enter the full path to cmake.\n",
             "Upgrade to CMake 3.22 or later. Check cmake --version and select the new executable in Advanced settings.\n",
             "CMake cached a different source or generator. Choose a new empty build directory and retry.\n",
             "Unknown generator. Run cmake --help for available names and enter one name, such as Ninja.\n",
             "Build tool unavailable. Install the selected generator's tool and add it to PATH. For Ninja, check ninja --version and restart the editor.\n",
             "Qt 6 was not found or is incomplete. Set Qt installation to the matching kit root containing lib/cmake/Qt6. Check Qt Widgets and Qt Test.\n",
             "Install a C++ compiler matching your Qt kit and add it to PATH. For MinGW, check g++ --version and restart the editor.\n",
             "Build finished successfully.\n"}) {
        const auto text = QCoreApplication::translate("MainWindow", source);
        QVERIFY2(!text.trimmed().isEmpty() && text != QString::fromLatin1(source), source);
        QVERIFY2(text.endsWith(QLatin1Char('\n')) && !text.contains(QStringLiteral("\\n")), source);
    }
}

void LanguageSwitchTest::buildToolHintsFollowTheLanguageSwitch()
{
    MainWindow window;
    auto *generator = window.findChild<QLineEdit *>("buildGeneratorEdit");
    auto *kit = window.findChild<QLineEdit *>("qtPrefixEdit");
    auto *cmake = window.findChild<QLineEdit *>("cmakeExecutableEdit");
    QVERIFY(generator && kit && cmake);
    QVERIFY(window.setLanguage("en"));
    QVERIFY(generator->toolTip().contains("Ninja"));
    QVERIFY(kit->toolTip().contains("Qt6Config.cmake"));
    QVERIFY(cmake->toolTip().contains("3.22"));
    QVERIFY(window.setLanguage("zh_CN"));
    QVERIFY(generator->toolTip().contains(QStringLiteral("目录")));
    QVERIFY(kit->toolTip().contains(QStringLiteral("根目录")));
    QVERIFY(cmake->toolTip().contains(QStringLiteral("可执行文件")));
}

void LanguageSwitchTest::workspaceBrowseFollowsTheLanguageSwitch()
{
    MainWindow window;
    QVERIFY(window.setLanguage(QStringLiteral("en")));
    auto *browse = window.findChild<QPushButton *>(QStringLiteral("browseWorkspaceButton"));
    QVERIFY(browse);
    auto *path = window.findChild<QLineEdit *>(QStringLiteral("workspacePathEdit"));
    auto *form = qobject_cast<QFormLayout *>(path->parentWidget()->parentWidget()->layout());
    QVERIFY(form);
    auto *label = qobject_cast<QLabel *>(form->labelForField(path->parentWidget()));
    QVERIFY(label);
    QCOMPARE(browse->text(), QStringLiteral("Browse..."));
    QCOMPARE(browse->toolTip(), QStringLiteral("Choose an existing workspace directory"));
    QCOMPARE(label->text(), QStringLiteral("Workspace root"));
    QVERIFY(window.setLanguage(QStringLiteral("zh_CN")));
    QCOMPARE(browse->text(), QStringLiteral("浏览..."));
    QCOMPARE(browse->toolTip(), QStringLiteral("选择已有的工作区目录"));
    QCOMPARE(label->text(), QStringLiteral("工作区根目录"));
    QVERIFY(window.setLanguage(QStringLiteral("en")));
    QCOMPARE(browse->text(), QStringLiteral("Browse..."));
    QCOMPARE(label->text(), QStringLiteral("Workspace root"));
}

void LanguageSwitchTest::switchesBetweenEnglishAndChineseAndPersistsChoice()
{
    {
        MainWindow w;
        QVERIFY(w.setLanguage("en"));
        auto *action = w.findChild<QAction *>("newV2ProjectAction");
        QVERIFY(action);
        const auto english = action->text();
        QVERIFY(!english.isEmpty());
        QVERIFY(w.setLanguage("zh_CN"));
        QVERIFY(action->text() != english);
        QVERIFY(w.windowTitle().contains(QStringLiteral("蓝图编辑器")));
        QVERIFY(w.setLanguage("en"));
        QCOMPARE(action->text(), english);
        QVERIFY(w.setLanguage("zh_CN"));
    }
    MainWindow restored;
    QCOMPARE(restored.currentLanguage(), QStringLiteral("zh_CN"));
    QVERIFY(restored.setLanguage("en"));
    QCOMPARE(restored.currentLanguage(), QStringLiteral("en"));
}

void LanguageSwitchTest::generationActionsFollowTheLanguageSwitch()
{
    MainWindow window;
    QVERIFY(window.setLanguage(QStringLiteral("en")));
    auto *runtime = window.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction"));
    auto *legacy = window.findChild<QAction *>(QStringLiteral("generateLegacyModuleAction"));
    auto *aiMenu = window.findChild<QMenu *>(QStringLiteral("aiMenu"));
    QVERIFY(runtime && !legacy && aiMenu);
    QVERIFY(aiMenu->actions().contains(runtime));
    QCOMPARE(runtime->text(), QStringLiteral("Generate runtime module"));
    QVERIFY(window.setLanguage(QStringLiteral("zh_CN")));
    QCOMPARE(runtime->text(), QStringLiteral("生成运行时模块"));
    QVERIFY(window.setLanguage(QStringLiteral("en")));
    QCOMPARE(runtime->text(), QStringLiteral("Generate runtime module"));
    QCOMPARE(window.findChild<QAction *>(QStringLiteral("generateSelectedNodeAction")), runtime);
}

QTEST_MAIN(LanguageSwitchTest)

#include "tst_language_switch.moc"
