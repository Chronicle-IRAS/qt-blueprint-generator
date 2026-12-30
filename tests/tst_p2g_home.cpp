#include "app/blueprint_welcome_panel.h"
#include "ui/theme.h"

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QInputMethodEvent>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QtTest>

namespace {
struct HomeWindow : QWidget
{
    QAction create{"New Project..."};
    QAction open{"Open Project..."};
    BlueprintWelcomePanel *panel;

    HomeWindow()
    {
        create.setObjectName("newV2ProjectAction");
        open.setObjectName("openV2ProjectAction");
        create.setShortcut(QKeySequence::New);
        open.setShortcut(QKeySequence::Open);
        panel = new BlueprintWelcomePanel(&create, &open, this);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(panel);
        resize(1120, 740);
        show();
    }
};
}

class HomeTest final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light);
    }

    void promptAndRetry()
    {
        HomeWindow window;
        auto *panel = window.panel;
        auto *prompt = panel->findChild<QPlainTextEdit *>("homePrompt");
        auto *mode = panel->findChild<QComboBox *>("homeMode");
        auto *preview = panel->findChild<QPushButton *>("homePreview");
        auto *feedback = panel->findChild<QLabel *>("homeFeedback");
        QVERIFY(prompt && mode && preview && feedback);
        QVERIFY(!panel->useAi());
        QSignalSpy requests(panel, &BlueprintWelcomePanel::draftRequested);

        panel->setPrompt(" \n ");
        preview->click();
        QVERIFY(requests.isEmpty() && feedback->isVisible());
        panel->setPrompt(QString(4097, 'x'));
        QTest::keyClick(prompt, Qt::Key_Return);
        QVERIFY(requests.isEmpty() && feedback->isVisible());

        panel->setPrompt("Button counter");
        QTest::keyClick(prompt, Qt::Key_Return, Qt::ShiftModifier);
        QTest::keyClicks(prompt, "increment by 20");
        QCOMPARE(panel->prompt(), QStringLiteral("Button counter\nincrement by 20"));
        QVERIFY(requests.isEmpty() && !feedback->isVisible());
        QTest::keyClick(prompt, Qt::Key_Return);
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.first().at(0).toString(), panel->prompt());
        QVERIFY(!requests.first().at(1).toBool());

        // Returning from preview may bring back a revised request or a diagnostic.
        const QString revision = "Button counter, initial value 8, increment by 35";
        panel->setPrompt(revision);
        panel->setUseAi(true);
        panel->setDraftFeedback("Retry after selecting a provider.");
        panel->retranslateUi();
        QCOMPARE(mode->currentIndex(), 1);
        QCOMPARE(prompt->toPlainText(), revision);
        QVERIFY(feedback->isVisible());
        preview->click();
        QCOMPARE(requests.size(), 2);
        QCOMPARE(requests.last().at(0).toString(), revision);
        QVERIFY(requests.last().at(1).toBool());
        QVERIFY(!feedback->isVisible());

        window.create.setEnabled(false);
        QTest::keyClick(prompt, Qt::Key_Return);
        preview->click();
        QCOMPARE(requests.size(), 2);
        window.create.setEnabled(true);
        mode->setCurrentIndex(0);
        panel->setPrompt(QString(4096, 'x'));
        preview->click();
        QCOMPARE(requests.size(), 3);
        QVERIFY(!requests.last().at(1).toBool());
    }

    void imeDoesNotSubmit()
    {
        HomeWindow window;
        auto *prompt = window.findChild<QPlainTextEdit *>("homePrompt");
        QVERIFY(prompt);
        QSignalSpy requests(window.panel, &BlueprintWelcomePanel::draftRequested);
        window.panel->setPrompt("counter");
        QInputMethodEvent composing("jia", {});
        QApplication::sendEvent(prompt, &composing);
        QTest::keyClick(prompt, Qt::Key_Return);
        QVERIFY(requests.isEmpty());
        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("加"));
        QApplication::sendEvent(prompt, &commit);
        QTest::keyClick(prompt, Qt::Key_Return);
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.first().at(0).toString(), QStringLiteral("counter加"));
    }

    void templatesWaitForPreview()
    {
        HomeWindow window;
        auto *panel = window.panel;
        auto *button = panel->findChild<QPushButton *>("homeCounterTemplate");
        auto *menu = panel->findChild<QMenu *>("homeTemplateMenu");
        auto *prompt = panel->findChild<QPlainTextEdit *>("homePrompt");
        QVERIFY(button && menu && prompt);
        QSignalSpy requests(panel, &BlueprintWelcomePanel::draftRequested);
        panel->setPrompt("my original requirement");
        button->click();
        QVERIFY(panel->prompt().contains("8") && panel->prompt().contains("20"));
        prompt->undo();
        QCOMPARE(panel->prompt(), QStringLiteral("my original requirement"));
        QSet<QString> samples;
        for (auto *item : menu->actions()) {
            item->trigger();
            QVERIFY(!panel->prompt().isEmpty());
            samples.insert(panel->prompt());
        }
        QVERIFY(samples.size() >= 3);
        QVERIFY(requests.isEmpty());
        panel->setPrompt({});
        prompt->undo();
        QVERIFY(panel->prompt().isEmpty());
    }

    void projectDropsFollowHome()
    {
        QTemporaryDir project;
        QVERIFY(project.isValid());
        QFile file(project.filePath("blueprint.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{}");
        file.close();
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(project.path())});
        const auto drop = [&mime](QWidget *target) {
            const auto actions = Qt::CopyAction | Qt::MoveAction;
            QDragEnterEvent enter(QPoint(5, 5), actions, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &enter);
            if (!enter.isAccepted()) return false;
            QDropEvent event(QPointF(5, 5), actions, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &event);
            return event.isAccepted() && event.dropAction() == Qt::CopyAction;
        };

        HomeWindow window;
        window.setAcceptDrops(true);
        auto *panel = window.panel;
        panel->setPrompt("retained requirement");
        QSignalSpy requests(panel, &BlueprintWelcomePanel::projectDropped);
        QVERIFY(drop(&window));
        QCOMPARE(requests.size(), 1);
        QWidget stack;
        stack.setAcceptDrops(true);
        auto *layout = new QVBoxLayout(&stack);
        layout->addWidget(panel);
        stack.show();
        panel->show();
        QVERIFY(!drop(&window));
        QVERIFY(drop(&stack));
        QVERIFY(drop(panel));
        QCOMPARE(requests.size(), 3);
        QCOMPARE(requests.last().first().toString(), project.path());
        QCOMPARE(panel->prompt(), QStringLiteral("retained requirement"));
    }

    void navigationAndCompactLayout()
    {
        HomeWindow window;
        auto *panel = window.panel;
        auto *toggle = panel->findChild<QPushButton *>("homeNavigationToggle");
        auto *back = panel->findChild<QPushButton *>("homeReturn");
        auto *open = panel->findChild<QPushButton *>("openV2ProjectActionButton");
        auto *recent = panel->findChild<QPushButton *>("welcomeRecentProjects");
        auto *preview = panel->findChild<QPushButton *>("homePreview");
        QVERIFY(toggle && back && open && recent && preview);
        QVERIFY(!back->isVisible() && open->isVisible());
        panel->setReturnAvailable(true);
        QSignalSpy returned(panel, &BlueprintWelcomePanel::returnRequested);
        back->click();
        QCOMPARE(returned.size(), 1);

        QSignalSpy chosen(panel, &BlueprintWelcomePanel::projectDropped);
        const auto path = QDir::temp().absoluteFilePath("project & tests");
        panel->setRecentProjects({"ignored relative path", path});
        const auto entries = recent->menu()->actions();
        QCOMPARE(entries.size(), 1);
        window.open.setEnabled(false);
        entries.first()->trigger();
        QVERIFY(chosen.isEmpty());
        window.open.setEnabled(true);
        entries.first()->trigger();
        QCOMPARE(chosen.size(), 1);
        QCOMPARE(chosen.first().first().toString(), path);

        panel->setPrompt("pending draft");
        window.resize(420, 300);
        QTRY_VERIFY(!open->isVisible() && toggle->isVisible());
        const auto inside = [panel](QWidget *widget) {
            const QRect bounds(widget->mapTo(panel, QPoint()), widget->size());
            return widget->isVisible() && panel->rect().contains(bounds);
        };
        QTRY_VERIFY(inside(preview) && inside(back));
        toggle->click();
        QTRY_VERIFY(inside(open));
        panel->focusPrompt();
        QTRY_VERIFY(inside(preview));
        window.resize(1150, 760);
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Dark);
        QTRY_VERIFY(inside(open));
        QTRY_VERIFY(inside(preview));
        QCOMPARE(panel->prompt(), QStringLiteral("pending draft"));
    }
};

QTEST_MAIN(HomeTest)
#include "tst_p2g_home.moc"
