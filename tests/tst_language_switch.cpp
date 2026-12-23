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
             "Check the CMake executable in Advanced settings.\n",
             "Install a C++ compiler and build tool, add them to PATH and select a matching generator.\n",
             "Qt 6 was not found. Set Qt installation in Advanced settings.\n",
             "Build finished successfully.\n"}) {
        const auto text = QCoreApplication::translate("MainWindow", source);
        QVERIFY2(!text.trimmed().isEmpty() && text != QString::fromLatin1(source), source);
        QVERIFY2(text.endsWith(QLatin1Char('\n')) && !text.contains(QStringLiteral("\\n")), source);
    }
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
