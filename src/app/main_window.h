#pragma once

#include <QMainWindow>
#include <QHash>
#include <QPair>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QTranslator>
#include <QVector>

#include "blueprint/blueprint_document.h"
#include "app/blueprint_v2_history.h"
#include "app/blueprint_v2_layout.h"
#include "app/generation_controller.h"
#include "generation/review_store.h"
#include "ui/theme.h"
#include <QPointer>
#include <QJsonArray>
#include <QJsonObject>
#include <functional>
#include <memory>
#include <optional>
class BlueprintV2EditDialog;
class BlueprintV2LayoutStore;
class QFileSystemWatcher;

class BlueprintScene;
class BlueprintV2Reader;
enum class BlueprintV2TransportOutcome;
class BlueprintV2View;
class QStackedWidget;
class BuildService;
class WorkspaceBrowserWidget;
class CandidateReviewDialog;
class ExternalCodeDialog;
class QLabel;
class NodePropertiesEditor;
class QAction;
class QDockWidget;
class QEvent;
class QCloseEvent;
class QFormLayout;
class QGraphicsItem;
class QGraphicsView;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QToolBar;
class QToolButton;

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    explicit MainWindow(GenerationController::ClientFactory factory, QWidget *parent = nullptr);
    ~MainWindow() override;

    bool addNodeOfType(NodeType type);
    // Places a node with its top left corner at scenePosition; the toolbar entry keeps
    // using the view centre through addNodeOfType().
    bool addNodeOfTypeAt(NodeType type, const QPointF &scenePosition);
    const BlueprintDocument &document() const;
    BlueprintScene *scene() const;
    QGraphicsView *graphicsView() const;
    bool newProject();
    bool openProject(const QString &projectDirectory);
    void createV2Project(const QString &directory,
                         const QString &projectId,
                         const QString &projectName,
                         const QString &targetId,
                         const QJsonObject &registry);
    void openV2Project(const QString &directory, const QString &trustedBundlePath = {});
    bool isV2Mode() const { return m_v2Mode; }
    void exitV2Mode();
    bool saveV2Layout();
    bool isV2SemanticModified() const { return m_v2Mode && !m_v2Edits.isEmpty(); }
    bool isV2LayoutModified() const { return m_v2Mode && m_v2LayoutDirty; }
    bool isV2LayoutWritable() const { return m_v2Mode && m_v2LayoutWritable; }
    bool canUndoV2() const;
    bool canRedoV2() const;
    void undoV2();
    void redoV2();
    QJsonArray v2CatalogNodes() const { return m_v2CatalogNodes; }
    QString v2AcceptedSourceText() const;
    bool isV2GenerationAvailable() const;
    QString v2CompileError() const { return m_v2CompileError; }
    void recompileV2Project();
    BlueprintV2View *v2View() const { return m_v2View; }
    void setV2ReaderConfiguration(const QString &nodeExecutable, const QString &entryPoint, int timeoutMs = 15000);
    bool saveProject();
    bool saveProjectAs(const QString &projectDirectory);
    QString projectDirectory() const;
    bool isModified() const;
    QString currentLanguage() const;
    bool setLanguage(const QString &languageCode);
    void setTheme(EditorTheme::Theme theme);
    void setBuildToolConfiguration(const QString &cmakeExecutable,
                                   const QStringList &configureArguments,
                                   const QStringList &buildArguments = {});

signals:
    void v2LoadFinished(bool success);
    void v2CreateFinished(bool success);
    void v2PreviewFinished(bool success);
    void v2SaveFinished(bool success);
    void v2SaveAsFinished(bool success);
    void v2LayoutSaveFinished(bool success);
    void v2CompileFinished(bool success);
    void v2CatalogFinished(bool success);

protected:
    void changeEvent(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void chooseNewV2Project();
    void chooseOpenV2Project();
    void updateModePermissions();
    bool isV2WriteInFlight() const;
    void cancelV2Load();
    void cancelV2Compile();
    void cancelV2Catalog();
    void startV2Compile();
    void startV2Catalog();
    void finishV2Compile(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome);
    void finishV2Catalog(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome);
    void finishV2Operation(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome);
    void acceptV2Load(const QJsonObject &reply, const QString &directory, const QJsonObject &registry, bool alreadyConfirmed = false);
    void editV2Values();
    void requestV2TopologyEdits(const QJsonArray &edits);
    void applyV2HistoryState(const QJsonObject &reply, const QJsonArray &edits);
    bool saveV2LayoutInternal(bool bumpInteractionEpoch);
    void clearV2Resume();
    void updateV2LayoutUi();
    bool confirmV2Transition(std::function<void()> resume);
    void leaveV2Mode();
    bool canUseV2BuildExport() const;
    QString selectedV2NodeId() const;
    void invalidateV2GenerationContext(const QString &reason = {}, bool clearCompiledPlan = true, bool showFeedback = true);
    void cancelGeneration();
    void updateV2BlueprintWatcher();
    void clearV2BlueprintWatcher();
    void onV2BlueprintDiskChanged();
    enum class V2LayoutNotice { None, OpenFailed, Saved, SaveFailed };
    enum class V2CompileState { None, UnsavedDraft, Uncertain, Compiling, Compiled, Failed };
    enum class V2PreviewSource { None, EditDialog, Topology };
    struct PendingV2Preview {
        V2PreviewSource source = V2PreviewSource::None;
        QJsonArray candidateEdits;
    };
    struct PendingV2Catalog {
        quint64 catalogSerial = 0;
        quint64 projectEpoch = 0;
        quint64 documentEpoch = 0;
        QString directory;
        QString unitId;
        QString targetId;
        QJsonObject registry;
    };
    struct PendingV2Compile {
        quint64 compileSerial = 0;
        quint64 projectEpoch = 0;
        quint64 documentEpoch = 0;
        quint64 semanticEpoch = 0;
        QString directory;
        QString canonicalDirectory;
        QString sourceText;
        QString expectedSha256;
        QJsonObject registry;
    };
    struct V2CompileContext {
        quint64 projectEpoch = 0;
        quint64 documentEpoch = 0;
        quint64 semanticEpoch = 0;
        QString directory;
        QString canonicalDirectory;
        QString sourceText;
        QString sourceSha256;
        QJsonObject registry;
        QJsonObject targetIR;
        BlueprintDocument document;
        QString documentSha256;
        QString coreIrSha256;
        QString unitIrSha256;
    };
    struct V2GenerationSession {
        quint64 projectEpoch = 0;
        quint64 documentEpoch = 0;
        quint64 semanticEpoch = 0;
        QString directory;
        QString canonicalDirectory;
        QString sourceText;
        QString sourceSha256;
        QJsonObject registry;
        QJsonObject targetIR;
        QString documentSha256;
        QString coreIrSha256;
        QString unitIrSha256;
        QString workspace;
        QString nodeId;
    };
    bool verifyV2SessionContext(const V2GenerationSession &session, QString *error, bool invalidateOnFailure);
    QJsonObject m_v2Registry, m_pendingV2Registry, m_v2Baseline, m_v2Accepted;
    QJsonArray m_v2Edits, m_v2CatalogNodes;
    BlueprintV2History m_v2History;
    PendingV2Preview m_v2PendingPreview;
    QString m_v2Operation;
    QString m_v2EditorError;
    QString m_v2NodeExecutable;
    QString m_v2ReaderEntry;
    int m_v2TimeoutMs = 15000;
    bool m_v2Uncertain = false;
    QPointer<BlueprintV2EditDialog> m_v2Dialog;
    std::function<void()> m_v2Resume;
    quint64 m_v2ResumeEpoch = 0;
    quint64 m_v2ResumeSerial = 0;
    quint64 m_v2ResumeInteractionEpoch = 0;
    QString m_v2ResumeDirectory;
    quint64 m_v2InteractionEpoch = 0;
    quint64 m_v2DocumentEpoch = 0;
    quint64 m_v2SemanticEpoch = 0;
    quint64 m_v2CompileSerial = 0;
    quint64 m_v2CatalogSerial = 0;
    std::unique_ptr<BlueprintV2LayoutStore> m_v2LayoutStore;
    bool m_v2LayoutWritable = false;
    bool m_v2LayoutDirty = false;
    bool m_suppressV2LayoutDirty = false;
    V2LayoutNotice m_v2LayoutNotice = V2LayoutNotice::None;
    QString m_v2LayoutErrorDetail;
    BlueprintV2Reader *m_v2Reader = nullptr;
    BlueprintV2Reader *m_v2Compiler = nullptr;
    BlueprintV2Reader *m_v2CatalogReader = nullptr;
    QFileSystemWatcher *m_v2BlueprintWatcher = nullptr;
    BlueprintV2View *m_v2View = nullptr;
    QStackedWidget *m_canvasStack = nullptr;
    QAction *m_newV2Action = nullptr, *m_openV2Action = nullptr, *m_exitV2Action = nullptr, *m_saveV2LayoutAction = nullptr;
    bool m_v2Mode = false;
    bool m_legacyPropertiesVisible = true, m_legacyBuildVisible = true;
    QString m_v2Directory, m_v2CanonicalDirectory, m_pendingV2Directory;
    QString m_pendingV2SaveSourceText, m_pendingV2SaveExpectedSha256;
    QString m_pendingV2SaveAsDirectory, m_pendingV2SaveAsSourceText, m_pendingV2SaveAsExpectedSha256;
    BlueprintV2Layout m_pendingV2SaveAsLayout;
    std::function<bool()> m_createOriginUnchanged;
    QString m_v2BaselineSourceText, m_v2BaselineSha256;
    quint64 m_v2LoadSerial = 0;
    V2CompileState m_v2CompileState = V2CompileState::None;
    QString m_v2CompileError;
    QString m_v2CompileErrorCode;
    QString m_v2LastGenerationError;
    std::optional<PendingV2Catalog> m_v2PendingCatalog;
    std::optional<PendingV2Compile> m_v2PendingCompile;
    std::optional<V2CompileContext> m_v2CompileContext;
    std::optional<V2GenerationSession> m_v2ActiveGeneration;
    std::optional<V2GenerationSession> m_v2ReviewContext;
    bool applyLanguage(const QString &languageCode, bool persist);
    void applyTheme(EditorTheme::Theme theme, bool persist);
    void retranslateUi();
    void updateLanguageActions();
    void updateThemeActions();
    void showCanvasContextMenu(QGraphicsItem *target, const QPoint &screenPosition,
                               const QPointF &scenePosition);
    void cancelConnection();
    void editNodeFromCanvas(const QString &nodeId);
    void applyProperties();
    void updatePropertyEditor();
    void applyWorkspacePathEdit();
    void browseWorkspace();
    void finishAbortedWorkspaceOperationClick();
    bool prepareWorkspaceOperation();
    void startBuild();
    void exportProject();
    void resetWindowLayout();
    void appendBuildLog(const QString &text);
    QString selectedNodeId() const;
    void startGeneration(ProjectScaffolder::Mode mode);
    void resumeReview();
    void openReviewDialog(const BlueprintDocument &snapshot,
                          const QString &workspace,
                          ProjectScaffolder::Mode mode,
                          ReviewSession session,
                          std::optional<V2GenerationSession> v2Session);
    void updateGenerationUi();
    void showValidationDiagnostics();
    void invalidateGenerationContext();
    void markProjectSaved();
    void updateProjectTitle();
    bool confirmProjectTransition();
    bool chooseSaveProjectDirectory();
    void chooseOpenProjectDirectory();
    void resetProjectGenerationContext();
    void showExternalCodeManagement();
    void invalidateExternalCodeContext();

    BlueprintDocument m_document;
    BlueprintDocument m_savedDocument;
    QHash<QString, QPointF> m_savedLayout;
    QString m_projectDirectory;
    bool m_replacingProject = false;
    QMenu *m_fileMenu = nullptr;
    QAction *m_newProjectAction = nullptr;
    QAction *m_openProjectAction = nullptr;
    QAction *m_saveProjectAction = nullptr;
    QAction *m_saveProjectAsAction = nullptr;
    BlueprintDocument m_generationSnapshot;
    GenerationController *m_generationController = nullptr;
    QPointer<CandidateReviewDialog> m_reviewDialog;
    QPointer<ExternalCodeDialog> m_externalCodeDialog;
    bool m_reviewRegenerating = false;
    quint64 m_projectEpoch = 0;
    QAction *m_generateAction = nullptr;
    QAction *m_generateLegacyAction = nullptr;
    QAction *m_cancelGenerationAction = nullptr;
    QAction *m_resumeReviewAction = nullptr;
    QLabel *m_generationStatus = nullptr;
    QString m_generationNodeId;
    QTranslator m_translator;
    QString m_currentLanguage = QStringLiteral("en");
    BlueprintScene *m_scene = nullptr;
    QGraphicsView *m_view = nullptr;
    QToolBar *m_blueprintToolbar = nullptr;
    QToolButton *m_addNodeButton = nullptr;
    QMenu *m_addNodeMenu = nullptr;
    QVector<QPair<NodeType, QAction *>> m_addNodeActions;
    QLineEdit *m_connectionLabelEdit = nullptr;
    QAction *m_deleteAction = nullptr;
    QAction *m_connectAction = nullptr;
    QAction *m_cancelConnectionAction = nullptr;
    QAction *m_toolbarUndoAction = nullptr;
    QAction *m_toolbarRedoAction = nullptr;
    QAction *m_toolbarBuildAction = nullptr;
    QAction *m_toolbarExportAction = nullptr;
    QMenu *m_editMenu = nullptr;
    QAction *m_menuUndoAction = nullptr;
    QAction *m_menuRedoAction = nullptr;
    QMenu *m_viewMenu = nullptr;
    QAction *m_selectAllAction = nullptr;
    QAction *m_fitViewAction = nullptr;
    QAction *m_resetViewAction = nullptr;
    QMenu *m_aiMenu = nullptr;
    QAction *m_aiSettingsAction = nullptr;
    QAction *m_propertiesDockAction = nullptr;
    QAction *m_buildDockAction = nullptr;
    QAction *m_workspaceDockAction = nullptr;
    QAction *m_resetLayoutAction = nullptr;
    QMenu *m_languageMenu = nullptr;
    QAction *m_englishLanguageAction = nullptr;
    QAction *m_chineseLanguageAction = nullptr;
    QMenu *m_themeMenu = nullptr;
    QAction *m_lightThemeAction = nullptr;
    QAction *m_darkThemeAction = nullptr;
    EditorTheme::Theme m_theme = EditorTheme::Theme::Light;
    QDockWidget *m_propertiesDock = nullptr;
    NodePropertiesEditor *m_nodePropertiesEditor = nullptr;
    QPushButton *m_applyPropertiesButton = nullptr;
    QPushButton *m_manageExternalCodeButton = nullptr;
    BuildService *m_buildService = nullptr;
    QDockWidget *m_buildDock = nullptr;
    QDockWidget *m_workspaceDock = nullptr;
    WorkspaceBrowserWidget *m_workspaceBrowser = nullptr;
    QFormLayout *m_buildForm = nullptr;
    QLineEdit *m_workspacePathEdit = nullptr;
    QWidget *m_workspacePathRow = nullptr;
    QPushButton *m_browseWorkspaceButton = nullptr;
    bool m_workspaceOperationMousePressPending = false;
    bool m_workspaceOperationPreflightActive = false;
    bool m_deferredWorkspaceEdit = false;
    QLineEdit *m_buildDirectoryEdit = nullptr;
    QLineEdit *m_exportTargetEdit = nullptr;
    QLineEdit *m_cmakeExecutableEdit = nullptr;
    QLineEdit *m_configureArgumentsEdit = nullptr;
    QPushButton *m_buildProjectButton = nullptr;
    QPushButton *m_exportProjectButton = nullptr;
    QPlainTextEdit *m_buildLog = nullptr;
    QStringList m_buildArguments;
};
