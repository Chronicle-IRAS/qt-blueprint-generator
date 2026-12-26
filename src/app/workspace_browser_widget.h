#pragma once
#include <QWidget>
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <functional>
#include "workspace/workspace_file_policy.h"
class QLabel;
class QPushButton;
class QTreeView;
class QPlainTextEdit;
class QStandardItemModel;
class QStandardItem;

class WorkspaceBrowserWidget final : public QWidget
{
    Q_OBJECT
public:
    explicit WorkspaceBrowserWidget(QWidget *parent = nullptr);
    bool setWorkspacePath(const QString &workspace);
    void setManagedWorkspace(const QString &workspace);
    bool refresh();
    void openFile(const QString &relative);
    bool saveCurrentFile();
    void setReadOnly(bool readOnly);
    bool requestCanDiscardChanges(std::function<void()> *deferredDiscard = nullptr);
    bool hasUnsavedChanges() const;
    QString workspacePath() const;
protected:
    void changeEvent(QEvent *event) override;
private:
    enum class Status { Missing, EmptyProject, Ready, Limited, Selected, EmptyFile, Unsafe, ReadError, Unsupported, TooLarge, SaveTooLarge, SaveFailed, ReloadFailed, DiskChanged };
    bool populate(QStandardItem *parent, const QString &relative, int depth, int &remaining);
    void retranslateUi();
    void trackTextChange(int position, int charsRemoved, int charsAdded);
    void discardChanges();
    bool reloadCurrentFile();
    QString m_workspace, m_managedWorkspace, m_root, m_currentPath;
    QString m_cleanText;
    QString m_saveError;
    QByteArray m_diskHash;
    QString m_rootIdentity, m_fileIdentity;
    bool m_hadBom = false;
    QStringList m_lineEndings;
    QStringList m_cleanLineEndings;
    QString m_observedText;
    struct LineEndingChange { qsizetype index; QStringList before, after; };
    QMap<int, LineEndingChange> m_lineEndingChanges;
    int m_undoSteps = 0;
    int m_selectionStart = 0, m_selectionEnd = 0;
    bool m_newCommand = false;
    bool m_trackingEdits = false;
    bool m_readOnly = false;
    QJsonObject m_manifest;
    WorkspaceFilePolicy::Kind m_kind = WorkspaceFilePolicy::Kind::UnknownProtected;
    Status m_status = Status::Missing;
    QTreeView *m_tree;
    QStandardItemModel *m_model;
    QPlainTextEdit *m_preview;
    QLabel *m_path, *m_statusLabel;
    QPushButton *m_refresh, *m_save;
};
