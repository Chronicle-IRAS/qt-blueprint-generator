#pragma once

#include <QFrame>

class QAction;
class QHBoxLayout;
class QLabel;
class QPushButton;

class BlueprintWelcomePanel final : public QFrame
{
    Q_OBJECT
public:
    BlueprintWelcomePanel(QAction *createProject, QAction *openProject, QWidget *parent);
    static QString projectDirectoryForPath(const QString &path);
    void setExampleEnabled(bool enabled);
    void setRecentProjects(const QStringList &directories);
    void retranslateUi();
    QSize sizeHint() const override;

signals:
    void exampleRequested();
    void projectDropped(const QString &directory);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setDropReady(bool ready);
    void adaptToViewport();

    QPushButton *m_openButton = nullptr;
    bool m_dropReady = false;
    QLabel *m_icon;
    QLabel *m_title;
    QLabel *m_hint;
    QPushButton *m_example;
    QPushButton *m_recent;
    QHBoxLayout *m_actions;
    QWidget *m_shortcuts;
    QLabel *m_dropHint;
};
