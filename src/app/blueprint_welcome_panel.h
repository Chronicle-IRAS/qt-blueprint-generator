#pragma once

#include <QFrame>

class QAction;
class QComboBox;
class QLabel;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

class BlueprintWelcomePanel final : public QFrame
{
    Q_OBJECT
public:
    BlueprintWelcomePanel(QAction *createProject, QAction *openProject, QWidget *parent);
    static QString projectDirectoryForPath(const QString &path);
    void setExampleEnabled(bool enabled);
    void setRecentProjects(const QStringList &directories);
    void setReturnAvailable(bool available);
    void retranslateUi();
    QSize sizeHint() const override;

    QString prompt() const;
    bool useAi() const;
    void setPrompt(const QString &text);
    void setUseAi(bool enabled);
    void setDraftFeedback(const QString &message);
    void focusPrompt();
    void showTemplates();

signals:
    void exampleRequested();
    void projectDropped(const QString &directory);
    void draftRequested(const QString &prompt, bool useAi);
    void themeToggleRequested();
    void settingsRequested();
    void returnRequested();

protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void buildNavigation(QAction *createProject, QAction *openProject);
    void buildComposer();
    bool handleDrop(QEvent *event);
    void setDropReady(bool ready);
    void adaptToViewport();
    void refreshTheme();
    void updateModeHint();
    bool validatePrompt(bool showEmpty);
    void submit();

    QScrollArea *m_navigation = nullptr;
    QLabel *m_brandIcon = nullptr;
    QPushButton *m_closeNavigation;
    QPushButton *m_openButton;
    QPushButton *m_templates;
    QPushButton *m_example;
    QPushButton *m_recent;
    QLabel *m_noRecent;
    QVBoxLayout *m_recentList;
    QPushButton *m_theme;

    QWidget *m_main;
    QPushButton *m_toggle;
    QLabel *m_crumb;
    QPushButton *m_return;
    QLabel *m_modeHint;
    QPushButton *m_settings;
    QLabel *m_icon = nullptr;
    QLabel *m_title;
    QFrame *m_composer;
    QPlainTextEdit *m_prompt;
    QPushButton *m_insert;
    QLabel *m_target;
    QComboBox *m_mode;
    QPushButton *m_preview;
    QLabel *m_feedback;
    QWidget *m_chips;
    QMenu *m_templateMenu;
    QLabel *m_dropHint;

    bool m_dropReady = false;
    bool m_composing = false;
    bool m_returnAvailable = false;
    bool m_collapsed = false;
    bool m_showCompactNavigation = false;
};
