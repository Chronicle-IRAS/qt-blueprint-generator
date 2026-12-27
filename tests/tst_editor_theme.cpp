#include <QtTest>
#include <QApplication>
#include <QFormLayout>
#include <QHeaderView>
#include <QListWidget>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QTableWidget>
#include <QPushButton>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTranslator>
#include <QDockWidget>
#include <QGraphicsView>
#include <QToolBar>
#include <QAction>
#include <QFontInfo>
#include <QGraphicsView>
#include <QImage>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QVBoxLayout>
#include <cmath>
#include "ui/theme.h"
#include "app/main_window.h"
#include "app/ai_settings_dialog.h"
#include "app/candidate_review_dialog.h"

class EditorThemeTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { EditorTheme::apply(*qApp); }
    void reapplicationIsStable() {
        const auto palette = qApp->palette();
        const auto font = qApp->font();
        const auto style = qApp->styleSheet();
        EditorTheme::apply(*qApp);
        QCOMPARE(qApp->palette(), palette);
        QCOMPARE(qApp->font(), font);
        QCOMPARE(qApp->styleSheet(), style);
    }
    void lightPalette() {
        QCOMPARE(qApp->palette().color(QPalette::Window), QColor("#f1f5f9"));
        QCOMPARE(qApp->palette().color(QPalette::Highlight), QColor("#1d4ed8"));
        if (QGuiApplication::platformName() == "windows")
            QVERIFY(QFontInfo(EditorTheme::codeFont()).fixedPitch());
    }
    void darkPalette() {
        // Identity values of the dark set, read straight from the theme so the slot stays
        // independent of whatever theme is applied (and of any stored setting).
        const auto &dark = EditorTheme::colors(EditorTheme::Theme::Dark);
        QCOMPARE(dark.window, QColor("#0f172a"));
        QCOMPARE(dark.canvas, QColor("#0b1220"));
        QCOMPARE(dark.surface, QColor("#1e293b"));
        QCOMPARE(dark.accent, QColor("#2563eb"));
    }
    void textContrast_data() {
        QTest::addColumn<int>("theme");
        QTest::newRow("Light") << static_cast<int>(EditorTheme::Theme::Light);
        QTest::newRow("Dark") << static_cast<int>(EditorTheme::Theme::Dark);
    }
    void textContrast() {
        QFETCH(int, theme);
        auto luminance = [](QColor color) {
            auto channel = [](double value) { return value <= .04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4); };
            return .2126 * channel(color.redF()) + .7152 * channel(color.greenF()) + .0722 * channel(color.blueF());
        };
        const auto &c = EditorTheme::colors(static_cast<EditorTheme::Theme>(theme));
        auto contrast = [&luminance](const QColor &first, const QColor &second) {
            const double a = luminance(first), b = luminance(second);
            return (qMax(a, b) + .05) / (qMin(a, b) + .05);
        };
        // WCAG AA for text on the surface it is painted on.
        for (auto pair : {qMakePair(c.text, c.surface), qMakePair(c.textMuted, c.window),
                          qMakePair(c.onAccent, c.accent), qMakePair(c.disabledText, c.disabledSurface),
                          qMakePair(c.nodeHeaderText, c.nodeHeader), qMakePair(c.text, c.diffAdded),
                          qMakePair(c.text, c.diffRemoved)}) {
            QVERIFY(contrast(pair.first, pair.second) >= 4.5);
        }
        // Outlines, ports and selections only have to be told apart from the shape they belong to.
        for (auto pair : {qMakePair(c.nodeBorder, c.nodeBody), qMakePair(c.edge, c.canvas),
                          qMakePair(c.selection, c.nodeBody), qMakePair(c.selection, c.canvas),
                          qMakePair(c.portInput, c.nodeBody), qMakePair(c.portOutput, c.nodeBody),
                          qMakePair(c.portCompatible, c.nodeBody), qMakePair(c.textMuted, c.surfaceAlt)}) {
            QVERIFY(contrast(pair.first, pair.second) >= 3.0);
        }
        // The grid lines and the node body stay deliberately soft against the canvas, and the
        // borders stay soft against the window and the accent: the dark theme keeps them as
        // subtle as the light one, so those pairs are excluded on purpose.
    }
    // Reapplied after every slot: a failing assertion above must not leave the rest of the
    // binary running under the dark theme.
    void cleanup() { EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light); }
    void disabledControlsDoNotLookLikeEnabledOnes() {
        for (auto theme : {EditorTheme::Theme::Light, EditorTheme::Theme::Dark}) {
            EditorTheme::setTheme(*qApp, theme);
            const auto &c = EditorTheme::colors(theme);
            // The disabled state has to stay visible, so it may not reuse the enabled surface.
            QVERIFY(c.disabledSurface != c.surface);
            QVERIFY(c.disabledText != c.text);

            QWidget container;
            auto *layout = new QVBoxLayout(&container);
            auto *enabled = new QPushButton(&container);
            auto *disabled = new QPushButton(&container);
            disabled->setEnabled(false);
            enabled->setFixedSize(120, 32);
            disabled->setFixedSize(120, 32);
            layout->addWidget(enabled);
            layout->addWidget(disabled);
            container.resize(160, 96);
            container.show();
            QTest::qWait(20);
            const QImage shot = container.grab().toImage();
            QCOMPARE(shot.pixelColor(enabled->geometry().center()), c.surface);
            QCOMPARE(shot.pixelColor(disabled->geometry().center()), c.disabledSurface);
        }
    }
    void buildFormScrollsIndependently() {
        MainWindow window;
        auto *scroll = window.findChild<QScrollArea *>("buildFormScrollArea");
        QVERIFY(scroll);
        QVERIFY(scroll->widgetResizable());
        QCOMPARE(window.findChild<QPlainTextEdit *>("buildLog")->font().family(), EditorTheme::codeFont().family());
        window.resize(1280, 800);
        window.show();
        auto *dock = window.findChild<QDockWidget *>("buildExportDock");
        QVERIFY(dock);
        dock->show();
        auto *advanced = window.findChild<QPushButton *>("advancedBuildButton");
        auto *target = window.findChild<QLineEdit *>("exportTargetEdit");
        QVERIFY(advanced && target && !scroll->isVisible());
        advanced->click();
        QTRY_VERIFY(scroll->isVisible() && scroll->verticalScrollBar()->maximum() > 0);
        // Three directory rows fit without scrolling. Extra build settings
        // stay in the scroll area instead of displacing the canvas.
        auto *row = target->parentWidget();
        QTRY_VERIFY(scroll->viewport()->rect().contains(QRect(row->mapTo(scroll->viewport(), QPoint()), row->size())));
        QVERIFY(scroll->height() <= 112);
        // Resizing the scroll area queues a second layout pass in QMainWindow.
        QTRY_VERIFY(dock->height() <= 280);
        // Native Windows may constrain the requested size to the available screen.
        QVERIFY(window.centralWidget()->height() >= window.height() - 380);
        auto *splitter = window.findChild<QSplitter *>("buildOutputSplitter");
        auto *log = window.findChild<QPlainTextEdit *>("buildLog");
        auto *summary = window.findChild<QLabel *>("buildProjectSummary");
        auto *copy = window.findChild<QPushButton *>("copyBuildLogButton");
        auto *clear = window.findChild<QPushButton *>("clearBuildLogButton");
        QVERIFY(splitter && log && summary && copy && clear);
        QCOMPARE(splitter->orientation(), Qt::Horizontal);
        QVERIFY(!splitter->childrenCollapsible());
        const int summaryHeight = summary->height();
        const int buttonHeight = advanced->height();
        const int formHeight = scroll->height();
        const int dockHeight = dock->height();
        window.resizeDocks({dock}, {dockHeight + 100}, Qt::Vertical);
        QTRY_VERIFY(scroll->height() > formHeight);
        QCOMPARE(scroll->height() - formHeight, dock->height() - dockHeight);
        QCOMPARE(log->height(), scroll->height());
        QCOMPARE(summary->height(), summaryHeight);
        QCOMPARE(advanced->height(), buttonHeight);
        splitter->setSizes({500, 500});
        const int logWidth = log->width();
        advanced->click();
        QTRY_COMPARE(log->width(), splitter->width());
        advanced->click();
        QTRY_COMPARE(log->width(), logWidth);
        log->setPlainText("configure\nbuild");
        clear->click();
        QVERIFY(log->document()->isEmpty());
        auto *action = window.findChild<QAction *>("generateSelectedNodeAction");
        QVERIFY(action);
        QCOMPARE(window.findChild<QToolBar *>("blueprintToolbar")->widgetForAction(action)->property("role").toString(), QString("primary"));
    }
    void settingsWrapFields_data() {
        QTest::addColumn<bool>("chinese");
        QTest::newRow("English") << false;
        QTest::newRow("Chinese") << true;
    }
    void settingsSaveUsesPrimaryColors() {
        AiSettingsDialog dialog;
        dialog.show();
        QApplication::processEvents();
        auto *save = dialog.findChild<QPushButton *>("aiSettingsSaveButton");
        QVERIFY(save);
        QCOMPARE(save->palette().color(QPalette::Button), EditorTheme::colors().accent);
        QCOMPARE(save->palette().color(QPalette::ButtonText), EditorTheme::colors().onAccent);
    }
    void settingsWrapFields() {
        QFETCH(bool, chinese);
        QTranslator translator;
        if (chinese) {
            QVERIFY(translator.load(":/i18n/BlueprintEditor_zh_CN.qm"));
            qApp->installTranslator(&translator);
        }
        AiSettingsDialog dialog;
        QCOMPARE(dialog.findChild<QFormLayout *>()->rowWrapPolicy(), QFormLayout::WrapLongRows);
        QVERIFY(dialog.findChild<QLabel *>("aiApiKeyStatusLabel")->wordWrap());
        QVERIFY(dialog.findChild<QLabel *>("aiConnectionStatusLabel")->wordWrap());
        auto *form = dialog.findChild<QFormLayout *>();
        auto *label = qobject_cast<QLabel *>(form->labelForField(dialog.findChild<QLineEdit *>("aiEndpointEdit")));
        QVERIFY(label);
        QVERIFY(!label->text().isEmpty());
        QCOMPARE(label->text(), QCoreApplication::translate("AiSettingsDialog", "Chat Completions Endpoint"));
        QCOMPARE(form->rowCount(), 7);
        for (int row = 0; row < form->rowCount(); ++row) {
            auto *item = form->itemAt(row, QFormLayout::LabelRole);
            QVERIFY(item);
            auto *rowLabel = qobject_cast<QLabel *>(item->widget());
            QVERIFY(rowLabel);
            QVERIFY(!rowLabel->text().isEmpty());
        }
    }
    void candidateKeepsEditorsVisible_data() {
        QTest::addColumn<bool>("chinese");
        QTest::newRow("English") << false;
        QTest::newRow("Chinese") << true;
    }
    void candidateKeepsEditorsVisible() {
        QFETCH(bool, chinese);
        QTranslator translator;
        if (chinese) {
            QVERIFY(translator.load(":/i18n/BlueprintEditor_zh_CN.qm"));
            qApp->installTranslator(&translator);
        }
        CandidateReviewDialog dialog(BlueprintDocument{}, {}, {}, GenerationResult{});
        auto *splitter = dialog.findChild<QSplitter *>();
        QVERIFY(!splitter->childrenCollapsible());
        QVERIFY(dialog.findChild<QListWidget *>("candidateFiles")->maximumHeight() <= 112);
        dialog.resize(960, 640);
        dialog.show();
        QTest::qWait(20);
        QCOMPARE(dialog.width(), 960);
        QVERIFY(dialog.findChild<QPushButton *>("cancelRemainingButton")->y() >
                dialog.findChild<QPushButton *>("acceptCandidateButton")->y());
        for (auto *button : dialog.findChildren<QPushButton *>())
            QVERIFY(button->width() >= button->sizeHint().width());
    }
};
QTEST_MAIN(EditorThemeTest)
#include "tst_editor_theme.moc"
