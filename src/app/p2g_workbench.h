#pragma once

#include <QWidget>

class QAction;
class QLabel;
class QMenu;
class QScrollArea;
class QSplitter;
class QStackedLayout;
class QToolButton;
class QVBoxLayout;

// Owns the presentation of an open project. Project actions and all document
// state stay with their existing controllers, even while a pane is hidden.
class P2GWorkbench final : public QWidget
{
    Q_OBJECT

public:
    enum class Mode { Chat, Blueprint, Split };
    Q_ENUM(Mode)

    struct Actions {
        QAction *newProject = nullptr;
        QAction *openProject = nullptr;
        QAction *history = nullptr;
        QAction *settings = nullptr;
        QAction *run = nullptr;
        QAction *save = nullptr;
        QAction *home = nullptr;
        QAction *output = nullptr;
    };

    // The workbench takes ownership of all three panes and the output bar.
    P2GWorkbench(QWidget *canvas, QWidget *chat, QWidget *properties, QWidget *parent = nullptr);
    void setActions(const Actions &actions);
    void setOutputBar(QWidget *bar);
    // With no project, the welcome panel lives inside the canvas viewport.
    // A separate landing page can cover a live project without replacing it.
    void setHomeVisible(bool home, QWidget *landing = nullptr);
    // A review temporarily covers the workspace. Passing nullptr returns to
    // the project without closing the review or discarding its draft.
    void showReview(QWidget *review);
    void setProjectName(const QString &name);
    void setRecentProjects(const QStringList &directories);

    Mode mode() const { return m_mode; }
    bool isNavigationVisible() const;
    bool isPropertiesVisible() const;

public slots:
    void setMode(Mode mode);
    void setNavigationVisible(bool visible);
    void setPropertiesVisible(bool visible);
    void resetLayout();

signals:
    void modeChanged(Mode mode);
    void navigationVisibilityChanged(bool visible);
    void propertiesVisibilityChanged(bool visible);
    void recentProjectRequested(const QString &directory);
    void nodeLibraryRequested();
    void templatesRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void setPage(QWidget *page);
    void createNavigation();
    QWidget *createHeader();
    void retranslateUi();
    void updateLayout();
    void updateCenterLayout(int width);
    void updateProjectTitle();

    bool m_home = false;
    Mode m_mode = Mode::Blueprint;
    bool m_navigationEnabled = true;
    bool m_propertiesEnabled = true;
    bool m_showNarrowNavigation = false;
    bool m_showNarrowProperties = false;
    int m_chatPercent = 34;
    int m_propertiesPercent = 25;

    QStackedLayout *m_pages;
    QWidget *m_workspace;
    QWidget *m_header;
    QWidget *m_canvas;
    QWidget *m_chat;
    QWidget *m_properties;
    QWidget *m_outputBar = nullptr;
    QSplitter *m_center;
    QSplitter *m_desk;
    QScrollArea *m_navigation;
    QLabel *m_brandIcon;
    QLabel *m_projectName;
    QString m_title;
    QLabel *m_recentTitle;
    QVBoxLayout *m_recentLayout;
    QMenu *m_recentMenu;
    Actions m_commands;
    QList<QMetaObject::Connection> m_bindings;
    QAction *m_library;
    QAction *m_templates;
    QToolButton *m_toggleNavigation;
    QToolButton *m_toggleProperties;
    QToolButton *m_chatMode;
    QToolButton *m_blueprintMode;
    QToolButton *m_splitMode;
    QToolButton *m_run;
    QToolButton *m_save;
    QToolButton *m_output;
    QToolButton *m_more;
};
