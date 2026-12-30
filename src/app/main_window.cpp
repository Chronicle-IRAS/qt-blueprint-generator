#include "app/project_paths.h"
#include "app/workflow_guidance.h"
#include "app/project_history_dialog.h"
#include <QClipboard>
#include <QUuid>
#include "app/main_window.h"
#include "app/workspace_browser_widget.h"
#include "app/blueprint_v2_layout.h"
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "app/blueprint_suggestion_dialog.h"
#include "app/blueprint_v2_view.h"
#include "app/blueprint_welcome_panel.h"
#include "app/p2g_chat.h"
#include "app/p2g_context.h"
#include "app/p2g_draft.h"
#include "app/p2g_style.h"
#include "app/p2g_workbench.h"
#include "app/blueprint_v2_edit_dialog.h"
#include "app/editor_example.h"
#include "workspace/runtime_launcher.h"
#include "ui/theme.h"
#include "app/editor_chrome.h"

#include "app/ai_settings_dialog.h"
#include "app/candidate_review_dialog.h"
#include "app/generation_progress_widget.h"
#include "app/validation_diagnostics_dialog.h"
#include "app/build_repair_dialog.h"
#include "blueprint/blueprint_serializer.h"

#include "generation/blueprint_v2_runtime.h"
#include "generation/generation_service.h"
#include "generation/workspace_io.h"
#include "workspace/build_deploy.h"
#include "workspace/build_environment.h"
#include "workspace/build_service.h"
#include "workspace/project_exporter.h"
#include "workspace/workspace_file_policy.h"

#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QThread>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QGraphicsView>
#include <QFileInfo>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSet>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTimer>
#include <QToolButton>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QSignalBlocker>
#include <QSettings>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QStatusBar>
#include <QToolBar>
#include <QUrl>
#include <QMouseEvent>
#include <QTextCursor>
#include <QTextEdit>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "generation/windows_path_p.h"
#endif

namespace {

// A dock asks for the entire form's size hint when first opened. Prefer
// three directory rows initially, without capping subsequent user resizes.
class BuildOutputSplitter final : public QSplitter
{
public:
    using QSplitter::QSplitter;
    QSize sizeHint() const override
    {
        auto hint = QSplitter::sizeHint();
        hint.setHeight(104);
        return hint;
    }
};

bool loadedContentMatchesRegistry(const QJsonObject &reply, const QJsonObject &registry);
QString libraryReadOnlyHint(const QJsonObject &baseline, const QJsonObject &registry, const QString &fallback);

QString normalizedProjectDirectory(const QString &directory)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(directory));
}

#ifdef Q_OS_WIN
QString windowsFinalPath(const QString &path)
{
    const QString native = WorkspaceIo::nativeAttributePath(path);
    HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()),
                                FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    QString result;
    const DWORD required = GetFinalPathNameByHandleW(handle, nullptr, 0,
                                                     FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (required != 0) {
        std::vector<wchar_t> buffer(static_cast<size_t>(required));
        const DWORD written = GetFinalPathNameByHandleW(handle, buffer.data(), required,
                                                        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (written != 0 && written < required)
            result = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(written));
    }
    CloseHandle(handle);
    if (result.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive))
        result = QStringLiteral("//") + result.mid(8);
    else if (result.startsWith(QStringLiteral("\\\\?\\")))
        result = result.mid(4);
    result.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return QDir::cleanPath(result);
}

bool windowsIsReparsePoint(const QString &path)
{
    const QString native = WorkspaceIo::nativeAttributePath(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return true;
    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(reinterpret_cast<LPCWSTR>(native.utf16()), &data);
    if (handle != INVALID_HANDLE_VALUE) {
        FindClose(handle);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            return true;
    }
    return false;
}
#endif

QString resolveCanonicalPath(const QString &path)
{
    if (path.trimmed().isEmpty())
        return {};
    QString existing = QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
    QString suffix;
    for (;;) {
        const QFileInfo info(existing);
        if (info.exists()) {
            QString canonical = info.canonicalFilePath();
#ifdef Q_OS_WIN
            const QString finalPath = windowsFinalPath(existing);
            if (!finalPath.isEmpty())
                canonical = finalPath;
#endif
            if (canonical.isEmpty())
                canonical = info.absoluteFilePath();
            canonical = QDir::cleanPath(QDir::fromNativeSeparators(canonical));
            return suffix.isEmpty() ? canonical : QDir::cleanPath(QDir(canonical).filePath(suffix));
        }
        const QString name = info.fileName();
        const QString parent = QDir::cleanPath(info.absolutePath());
        if (name.isEmpty() || parent == existing)
            return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
        suffix = suffix.isEmpty() ? name : QDir(name).filePath(suffix);
        existing = parent;
    }
}

bool pathsOverlap(const QString &first, const QString &second)
{
    if (first.isEmpty() || second.isEmpty())
        return false;
    auto normalize = [](QString value) {
        value = QDir::cleanPath(QDir::fromNativeSeparators(value));
#ifdef Q_OS_WIN
        value = value.toCaseFolded();
#endif
        while (value.size() > 1 && value.endsWith(QLatin1Char('/'))) {
            if (value.size() == 3 && value.at(1) == QLatin1Char(':'))
                break;
            value.chop(1);
        }
        return value;
    };
    auto isInsideOrEqual = [](const QString &child, const QString &parent) {
        if (child == parent)
            return true;
        if (parent.endsWith(QLatin1Char('/')))
            return child.startsWith(parent);
        return child.startsWith(parent + QLatin1Char('/'));
    };
    const QString a = normalize(first);
    const QString b = normalize(second);
    return isInsideOrEqual(a, b) || isInsideOrEqual(b, a);
}

bool isSafeAbsoluteDirectory(const QString &path, bool mustExist, const QString &roleLabel, QString *error)
{
    if (!WorkspaceFilePolicy::validatePathSpelling(path, error)) return false;
    const QString slashes = QDir::fromNativeSeparators(path);
    if (slashes.isEmpty() || !QDir::isAbsolutePath(slashes)) {
        if (error) *error = MainWindow::tr("%1 must be an absolute directory path.").arg(roleLabel);
        return false;
    }
#ifdef Q_OS_WIN
    if (slashes.startsWith(QStringLiteral("//")) || slashes.size() < 3 || !slashes.at(0).isLetter()
        || slashes.at(1) != QLatin1Char(':') || slashes.at(2) != QLatin1Char('/')) {
        if (error) *error = MainWindow::tr("%1 must be a local drive-absolute directory path.").arg(roleLabel);
        return false;
    }
#endif
    if (slashes.split(QLatin1Char('/')).contains(QStringLiteral(".."))) {
        if (error) *error = MainWindow::tr("%1 must not contain parent-directory traversal (..).").arg(roleLabel);
        return false;
    }
    const QString requested = QDir::cleanPath(slashes);
    QString cursor = requested;
    while (true) {
        const QFileInfo info(cursor);
        bool link = info.isSymbolicLink();
#ifdef Q_OS_WIN
        link = link || windowsIsReparsePoint(cursor);
#endif
        if (link) {
            if (error) *error = MainWindow::tr("%1 must not contain links or reparse points: %2").arg(roleLabel, cursor);
            return false;
        }
        if (info.exists()) {
            if (!info.isDir()) {
                if (error) {
                    *error = cursor == requested
                        ? MainWindow::tr("%1 must be a directory.").arg(roleLabel)
                        : MainWindow::tr("A %1 ancestor is not a directory: %2").arg(roleLabel, cursor);
                }
                return false;
            }
            const QDir parent(info.absolutePath());
            for (const QString &entry : parent.entryList(QDir::AllEntries | QDir::Hidden
                                                          | QDir::System | QDir::NoDotAndDotDot)) {
                if (entry.compare(info.fileName(), Qt::CaseInsensitive) == 0 && entry != info.fileName()) {
                    if (error) *error = MainWindow::tr("%1 path case alias is forbidden: %2").arg(roleLabel, cursor);
                    return false;
                }
            }
        } else {
            const QDir parent(info.absolutePath());
            if (parent.exists()) {
                for (const QString &entry : parent.entryList(QDir::AllEntries | QDir::Hidden
                                                              | QDir::System | QDir::NoDotAndDotDot)) {
                    if (entry.compare(info.fileName(), Qt::CaseInsensitive) == 0) {
                        if (error) *error = MainWindow::tr("%1 path case alias is forbidden: %2").arg(roleLabel, cursor);
                        return false;
                    }
                }
            }
        }
        const QString parent = QDir::cleanPath(info.absolutePath());
        if (parent == cursor)
            break;
        cursor = parent;
    }
    if (mustExist && !QFileInfo(requested).isDir()) {
        if (error) *error = MainWindow::tr("%1 must be an existing directory.").arg(roleLabel);
        return false;
    }
    return true;
}

QSet<QString> collectAncestorIdentities(const QString &path)
{
    QSet<QString> ids;
    QString cursor = QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
    while (!cursor.isEmpty()) {
        const QFileInfo info(cursor);
        if (info.exists()) {
            const QString id = WorkspaceFilePolicy::entryIdentity(cursor);
            if (!id.isEmpty())
                ids.insert(id);
        }
        const QString parent = QDir::cleanPath(info.absolutePath());
        if (parent == cursor)
            break;
        cursor = parent;
    }
    return ids;
}

bool overlapsByFileIdentity(const QString &candidatePath, const QString &blueprintDir)
{
    if (candidatePath.isEmpty() || blueprintDir.isEmpty())
        return false;
    const QString bpId = WorkspaceFilePolicy::entryIdentity(blueprintDir);
    const QSet<QString> candidateAncestors = collectAncestorIdentities(candidatePath);
    if (!bpId.isEmpty() && candidateAncestors.contains(bpId))
        return true;
    if (QFileInfo::exists(candidatePath)) {
        const QString candidateId = WorkspaceFilePolicy::entryIdentity(candidatePath);
        if (!candidateId.isEmpty() && collectAncestorIdentities(blueprintDir).contains(candidateId))
            return true;
    }
    return false;
}

QString explicitBuildSettingsKey(const ExplicitBuildSettings &values)
{
    const QChar unit(0x1f);
    const QChar field(0x1e);
    return QStringList{values.cmakeExecutable, values.generator, values.generatorPlatform,
                       values.buildConfiguration, values.qtPrefixPath, values.ninjaExecutable,
                       values.windeployqtExecutable, values.mingwBinDir, values.vsInstallationPath,
                       values.selectedPresetId, values.extraConfigureArguments.join(unit),
                       values.extraBuildArguments.join(unit)}.join(field);
}

bool outputFoldersOverlap(const QString &build, const QString &output)
{
    if (!QDir::isAbsolutePath(build) || !QDir::isAbsolutePath(output)) return false;
    const QString cleanFirst = QDir::cleanPath(QDir::fromNativeSeparators(build));
    const QString cleanSecond = QDir::cleanPath(QDir::fromNativeSeparators(output));
    const QString canonicalFirst = resolveCanonicalPath(cleanFirst);
    const QString canonicalSecond = resolveCanonicalPath(cleanSecond);
    return pathsOverlap(cleanFirst, cleanSecond)
        || (!canonicalFirst.isEmpty() && !canonicalSecond.isEmpty()
            && pathsOverlap(canonicalFirst, canonicalSecond))
        || overlapsByFileIdentity(cleanFirst, cleanSecond);
}

bool validateV2OutputPath(const QString &candidatePath,
                          bool mustExist,
                          const QString &blueprintDir,
                          const QString &canonicalBlueprintDir,
                          const QString &roleLabel,
                          QString *error,
                          QString *technicalError = nullptr)
{
    const QString label = roleLabel.isEmpty() ? MainWindow::tr("Directory") : roleLabel;
    if (candidatePath.trimmed().isEmpty()) {
        if (error) *error = MainWindow::tr("%1 is empty. Choose a directory or use Prepare output folders.").arg(label);
        if (technicalError) *technicalError = QStringLiteral("WORKSPACE_EMPTY");
        return false;
    }
    QString safetyError;
    if (!isSafeAbsoluteDirectory(candidatePath, /*mustExist=*/false, label, &safetyError)) {
        if (technicalError) *technicalError = safetyError;
        if (error) {
            if (safetyError.contains(QLatin1String("links or reparse points")))
                *error = MainWindow::tr("%1 must be a regular local folder without links or junctions.").arg(label);
            else if (safetyError.contains(QLatin1String("case alias")))
                *error = MainWindow::tr("%1 path spelling does not match the actual folder name on disk.").arg(label);
            else
                *error = safetyError;
        }
        return false;
    }
    const QString cleanCandidate = QDir::cleanPath(QDir::fromNativeSeparators(candidatePath));
    const QString canonicalCandidate = resolveCanonicalPath(cleanCandidate);
    const QString cleanBlueprint = QDir::cleanPath(QDir::fromNativeSeparators(blueprintDir));
    const QString liveCanonicalBlueprint = resolveCanonicalPath(cleanBlueprint);

    const QStringList bpVariants{cleanBlueprint, canonicalBlueprintDir, liveCanonicalBlueprint};
    const QStringList candVariants{cleanCandidate, canonicalCandidate};
    for (const QString &bp : bpVariants) {
        if (bp.isEmpty())
            continue;
        for (const QString &cand : candVariants) {
            if (cand.isEmpty())
                continue;
            if (pathsOverlap(bp, cand)) {
                if (error) {
                    *error = MainWindow::tr("%1 must be separate from the blueprint project directory (do not nest them).")
                                 .arg(label);
                }
                if (technicalError) {
                    *technicalError = QStringLiteral("PATH_OVERLAP: %1 overlaps %2").arg(cand, bp);
                }
                return false;
            }
        }
        if (overlapsByFileIdentity(cleanCandidate, bp)
            || (!canonicalCandidate.isEmpty() && overlapsByFileIdentity(canonicalCandidate, bp))) {
            if (error) {
                *error = MainWindow::tr("%1 must be separate from the blueprint project directory (do not nest them).")
                             .arg(label);
            }
            if (technicalError) {
                *technicalError = QStringLiteral("PATH_IDENTITY_OVERLAP: %1 overlaps %2").arg(cleanCandidate, bp);
            }
            return false;
        }
    }
    if (mustExist && !QFileInfo(cleanCandidate).isDir()) {
        if (technicalError) {
            *technicalError = QStringLiteral("DIRECTORY_MISSING: %1").arg(cleanCandidate);
        }
        if (error) {
            if (label == MainWindow::tr("Generated workspace")) {
                *error = MainWindow::tr("%1 does not exist yet because no source code has been generated. Choose an existing folder, create it, or restore the original workspace.").arg(label);
            } else {
                *error = MainWindow::tr("%1 must be an existing directory.").arg(label);
            }
        }
        return false;
    }
    return true;
}

// A custom workspace can outlive several Blueprint versions. Remember its
// local directory identity independently from the scaffold content digest.
QString workspaceOwnerKey(const QString &workspace)
{
    const QString id = WorkspaceFilePolicy::entryIdentity(workspace);
    if (id.isEmpty()) return {};
    return QStringLiteral("workflow/workspaceOwner/") + WorkspaceIo::sha256(
        id.toUtf8());
}

bool validateWorkspacePath(const QString &workspace, bool mustExist, const QString &project,
                           const QString &canonical, QString *error, QString *technical = nullptr)
{
    if (!validateV2OutputPath(workspace, mustExist, project, canonical, MainWindow::tr("Generated workspace"),
                              error, technical)) return false;
    if (!QFileInfo(QDir(workspace).filePath("generation-manifest.json")).exists()) return true;
    const auto key = workspaceOwnerKey(workspace);
    const auto owner = key.isEmpty() ? QString() : QSettings().value(key).toString();
    if (owner.isEmpty() || owner == ProjectPaths::directoryKey(project)) return true;
    if (technical) *technical = QStringLiteral("WORKSPACE_MISMATCH: project directory identity differs");
    return WorkspaceIo::fail(error, MainWindow::tr("Generated workspace is linked to a different project directory on this computer. Open the original project or choose an empty folder. Existing files are unchanged."));
}

bool verifyV2GeneratedWorkspace(const QString &workspace, BlueprintDocument document, QString *error,
                                QJsonObject *verifiedManifest = nullptr)
{
    const QFileInfo dirInfo(workspace);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        return WorkspaceIo::fail(
            error,
            MainWindow::tr("Generated workspace has no source code yet. Open Generation plan to generate source files first."));
    }

    QJsonObject manifest;
    QString manifestError;
    if (!WorkspaceIo::loadManifest(workspace, manifest, &manifestError)) {
        if (manifestError == QLatin1String("Scaffold manifest is missing")) {
            const QDir dir(workspace);
            if (dir.isReadable() && dir.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
                return WorkspaceIo::fail(
                    error,
                    MainWindow::tr("Generated workspace has no source code yet. Open Generation plan to generate source files first."));
            }
            return WorkspaceIo::fail(
                error,
                MainWindow::tr("Generated workspace is missing its generation manifest. Switch back to the original workspace if you already generated code, or choose an empty workspace to generate."));
        }
        return WorkspaceIo::fail(
            error,
            MainWindow::tr("Generated workspace could not be verified (%1). Check permissions or restore the original workspace.").arg(manifestError));
    }

    const QString snapshotPath = QStringLiteral("src/contracts/source-blueprint.json");
    std::optional<QByteArray> snapshot;
    QString snapshotError;
    if (!WorkspaceIo::read(workspace, QStringLiteral("generated-project/") + snapshotPath, snapshot, &snapshotError)) {
        return WorkspaceIo::fail(
            error,
            MainWindow::tr("Generated workspace could not read the blueprint snapshot (%1). Check permissions or restore the original workspace.").arg(snapshotError));
    }

    // The scaffolder orders the native source snapshot by node and edge ID.
    std::sort(document.nodes.begin(), document.nodes.end(), [](const BlueprintNode &a, const BlueprintNode &b) { return a.id < b.id; });
    std::sort(document.edges.begin(), document.edges.end(), [](const BlueprintEdge &a, const BlueprintEdge &b) { return a.id < b.id; });
    const auto source = BlueprintSerializer::toJson(document);
    const auto digest = WorkspaceIo::sha256(source);
    if (manifest.value("version") != 2 || !snapshot || *snapshot != source
        || manifest.value("blueprintSha256").toString() != digest
        || manifest.value("protectedFiles").toObject().value(snapshotPath).toString() != digest) {
        return WorkspaceIo::fail(
            error,
            WorkflowGuidance::workspaceDifference(manifest, snapshot, document));
    }
    if (verifiedManifest) *verifiedManifest = manifest;
    return true;
}

QString exampleOutputWarning(const EditorExample::Paths &paths)
{
    if (paths.build.isEmpty())
        return MainWindow::tr("Some example folders could not be verified. Choose the missing paths in Output settings before building or exporting.");
    if (paths.exportDirectory.isEmpty())
        return MainWindow::tr("Choose a new empty export folder in Output settings before exporting again.");
    return {};
}

bool sameProvider(const AiProviderSettings &a, const AiProviderSettings &b)
{
    return a.providerId == b.providerId && a.model == b.model && a.endpoint == b.endpoint
        && a.credentialSource == b.credentialSource;
}

QString v2ReviewSourceIdentity(const QString &sourceSha256, const QString &documentSha256,
                               const QString &coreIrSha256, const QString &unitIrSha256)
{
    return QStringLiteral("v2:%1:%2:%3:%4")
        .arg(sourceSha256, documentSha256, coreIrSha256, unitIrSha256);
}

bool verifyV2DiskBlueprintUnchanged(const QString &directory,
                                    const QString &expectedSourceText,
                                    const QString &expectedSha256,
                                    QString *error)
{
    if (directory.isEmpty() || expectedSha256.size() != 64) {
        if (error) *error = MainWindow::tr("Blueprint baseline is unavailable; explicitly reload before generating.");
        return false;
    }
    const QString filePath = QDir::cleanPath(QDir::fromNativeSeparators(
        QDir(directory).filePath(QStringLiteral("blueprint.json"))));
    const QFileInfo info(filePath);
    bool link = info.isSymbolicLink();
#ifdef Q_OS_WIN
    link = link || windowsIsReparsePoint(filePath);
#endif
    constexpr qsizetype SourceLimit = 8 * 1024 * 1024;
    if (!info.exists() || !info.isFile() || link || info.size() > SourceLimit) {
        if (error) *error = MainWindow::tr("Blueprint changed on disk or is unavailable. Explicitly reload before generating.");
        return false;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = MainWindow::tr("Cannot read Blueprint from disk. Explicitly reload before generating.");
        return false;
    }
    const QByteArray bytes = file.read(SourceLimit + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > SourceLimit
        || bytes.startsWith(QByteArray::fromHex("efbbbf"))) {
        if (error) *error = MainWindow::tr("Blueprint changed on disk or has invalid encoding. Explicitly reload before generating.");
        return false;
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString decoded = decoder.decode(bytes);
    if (decoder.hasError() || WorkspaceIo::sha256(bytes) != expectedSha256 || decoded != expectedSourceText) {
        if (error) *error = MainWindow::tr("Blueprint changed on disk since it was loaded. Explicitly reload before generating.");
        return false;
    }
    return true;
}

QString buildStageName(BuildStage stage)
{
    return stage == BuildStage::Configure ? QObject::tr("configure") : QObject::tr("build");
}

QString encodeCommandArguments(const QStringList &arguments)
{
    QStringList encoded;
    for (QString argument : arguments) {
        argument.replace(QLatin1Char('"'), QStringLiteral("\"\"\""));
        if (argument.isEmpty() || argument.contains(QLatin1Char(' ')) || argument.contains(QLatin1Char('\t')))
            argument = QLatin1Char('"') + argument + QLatin1Char('"');
        encoded.append(argument);
    }
    return encoded.join(QLatin1Char(' '));
}

void setFormLabel(QFormLayout *form, QWidget *field, const QString &text)
{
    if (auto *label = qobject_cast<QLabel *>(form->labelForField(field))) {
        label->setText(text);
    }
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : MainWindow(GenerationController::ClientFactory{}, parent)
{
}

MainWindow::MainWindow(GenerationController::ClientFactory factory, QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(tr("Blueprint Editor"));
    resize(1100, 700);

    m_v2View = new BlueprintV2View(this);
    m_v2View->setExternalHistoryManaged(true);
    m_v2LayoutStore = std::make_unique<BlueprintV2LayoutStore>();
    m_v2NodeExecutable = QStandardPaths::findExecutable(QStringLiteral("node"));
    m_v2ReaderEntry = QDir(QCoreApplication::applicationDirPath())
                          .filePath(QStringLiteral("v2-reader/tools/schema-contracts/blueprint-reader-cli.js"));
    m_v2Reader = new BlueprintV2Reader(this);
    m_v2Compiler = new BlueprintV2Reader(this);
    m_v2CatalogReader = new BlueprintV2Reader(this);
    m_v2BlueprintWatcher = new QFileSystemWatcher(this);
    connect(m_v2Reader,&BlueprintV2Reader::finished,this,&MainWindow::finishV2Operation);
    connect(m_v2Compiler,&BlueprintV2Reader::finished,this,&MainWindow::finishV2Compile);
    connect(m_v2CatalogReader,&BlueprintV2Reader::finished,this,&MainWindow::finishV2Catalog);
    connect(m_v2BlueprintWatcher,&QFileSystemWatcher::fileChanged,this,&MainWindow::onV2BlueprintDiskChanged);
    connect(m_v2BlueprintWatcher,&QFileSystemWatcher::directoryChanged,this,&MainWindow::onV2BlueprintDiskChanged);
    connect(m_v2View,&BlueprintV2View::editPropertiesRequested,this,&MainWindow::editV2Values);
    connect(m_v2View,&BlueprintV2View::topologyRequested,this,&MainWindow::requestV2TopologyEdits);
    connect(m_v2View,&BlueprintV2View::undoRequested,this,&MainWindow::undoV2);
    connect(m_v2View,&BlueprintV2View::redoRequested,this,&MainWindow::redoV2);
    connect(m_v2View,&BlueprintV2View::saveLayoutRequested,this,[this]{ saveV2Layout(); });
    connect(m_v2View,&BlueprintV2View::selectionChanged,this,[this]{
        if (!m_v2Mode) return;
        m_v2LastGenerationError.clear();
        updateGenerationUi();
    });
    connect(m_v2View, &BlueprintV2View::layoutMoveCommitted, this, [this] {
        if (!m_v2Mode) return;
        m_v2UndoTimeline.push_back(V2UndoKind::Layout);
        m_v2RedoTimeline.clear();
        m_v2LayoutDirty = m_v2View->isLayoutModified();
        ++m_v2InteractionEpoch;
        updateV2LayoutUi();
        updateProjectTitle();
        updateModePermissions();
    });
    connect(m_v2View, &BlueprintV2View::layoutChanged, this, [this](bool appliedPendingPlacement) {
        // A user placement takes effect during the accepted preview's scene rebuild.
        if (!m_v2Mode || (m_suppressV2LayoutDirty && !appliedPendingPlacement)) return;
        m_v2LayoutDirty = m_v2View->isLayoutModified();
        ++m_v2InteractionEpoch;
        updateV2LayoutUi();
        updateProjectTitle();
    });

    m_fileMenu = menuBar()->addMenu(tr("File"));
    m_fileMenu->setObjectName(QStringLiteral("fileMenu"));
    const auto addFileAction = [this](const QString &text, const QString &name,
                                      QKeySequence::StandardKey shortcut) {
        QAction *action = m_fileMenu->addAction(text);
        action->setObjectName(name);
        action->setShortcut(shortcut);
        return action;
    };
    m_newV2Action = addFileAction(tr("New Project..."), QStringLiteral("newV2ProjectAction"), QKeySequence::New);
    m_openV2Action = addFileAction(tr("Open Project..."), QStringLiteral("openV2ProjectAction"), QKeySequence::Open);
    m_recentMenu = m_fileMenu->addMenu(tr("Recent projects"));
    m_recentMenu->setObjectName("recentProjectsMenu");
    connect(m_recentMenu, &QMenu::aboutToShow, this, [this] {
        m_recentMenu->clear();
        for (const auto &directory : EditorChrome::recentDirectories()) {
            auto *entry = m_recentMenu->addAction(QDir::toNativeSeparators(directory).replace("&", "&&"));
            connect(entry, &QAction::triggered, this, [this, directory] {
                if (m_openV2Action->isEnabled()) openRecentV2Project(directory);
            });
        }
        if (m_recentMenu->isEmpty()) m_recentMenu->addAction(tr("No recent projects"))->setEnabled(false);
    });
    m_saveV2LayoutAction = m_fileMenu->addAction(tr("Save Layout"));
    m_saveV2LayoutAction->setObjectName(QStringLiteral("saveV2LayoutAction"));
    connect(m_newV2Action, &QAction::triggered, this, &MainWindow::chooseNewV2Project);
    connect(m_openV2Action, &QAction::triggered, this, [this] { chooseOpenV2Project(); });
    // Keep the real canvas in place. An empty viewport offers the same actions as File.
    auto *viewport = m_v2View->graphicsView()->viewport();
    // The routing warning and the welcome panel share one viewport layout.
    auto *overlays = viewport->layout();
    m_welcome = new BlueprintWelcomePanel(m_newV2Action, m_openV2Action, viewport);
    m_welcome->setRecentProjects(EditorChrome::recentDirectories());
    overlays->addWidget(m_welcome);
    overlays->setContentsMargins(0, 0, 0, 0);
    connect(m_welcome, &BlueprintWelcomePanel::projectDropped, this, [this](const QString &directory) {
        // Leave the native drag loop before showing a choice or loading.
        if (m_welcome->isVisible() && m_openV2Action->isEnabled() && !QApplication::activeModalWidget())
            openRecentV2Project(directory);
    }, Qt::QueuedConnection);
    m_offlineExampleAction = m_fileMenu->addAction(BlueprintWelcomePanel::tr("Try the offline example..."));
    m_offlineExampleAction->setObjectName("openOfflineExampleAction");
    connect(m_welcome, &BlueprintWelcomePanel::exampleRequested, m_offlineExampleAction, &QAction::trigger);
    connect(m_offlineExampleAction, &QAction::triggered, this, [this] {
        const auto parentDir = QFileDialog::getExistingDirectory(
            this, tr("Choose where to create a new example folder"));
        if (!parentDir.isEmpty()) openOfflineExample(parentDir);
    });
    connect(m_saveV2LayoutAction, &QAction::triggered, this, [this] { saveV2Layout(); });
    m_fileMenu->addSeparator();
    m_saveProjectAction = addFileAction(tr("Save"), QStringLiteral("saveProjectAction"), QKeySequence::Save);
    m_saveProjectAsAction = addFileAction(tr("Save As..."), QStringLiteral("saveProjectAsAction"), QKeySequence::SaveAs);
    m_saveProjectAsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
    m_projectHistoryAction = m_fileMenu->addAction(tr("Project history..."));
    m_projectHistoryAction->setObjectName("projectHistoryAction");
    connect(m_projectHistoryAction, &QAction::triggered, this, &MainWindow::showProjectHistory);
    connect(m_saveProjectAction, &QAction::triggered, this, [this] { saveProject(); });
    connect(m_saveProjectAsAction, &QAction::triggered, this, [this] { chooseSaveProjectDirectory(); });
    m_relocateLibraryAction = m_fileMenu->addAction(tr("Relocate node library..."));
    m_relocateLibraryAction->setObjectName(QStringLiteral("relocateNodeLibraryAction"));
    m_relocateLibraryAction->setToolTip(tr("Choose the trusted declaration JSON file whose complete plugin locks match this project"));
    m_relocateLibraryAction->setVisible(false);
    connect(m_relocateLibraryAction, &QAction::triggered, this, &MainWindow::relocateV2NodeLibrary);

    m_blueprintToolbar = addToolBar(tr("Blueprint"));
    m_blueprintToolbar->setObjectName(QStringLiteral("blueprintToolbar"));
    m_blueprintToolbar->setMovable(false);
    m_blueprintToolbar->setIconSize(QSize(18, 18));
    m_blueprintToolbar->addActions({m_newV2Action, m_openV2Action, m_relocateLibraryAction});
    m_blueprintToolbar->addSeparator();
    m_checkAction = m_fileMenu->addAction(tr("Save and check"));
    m_checkAction->setObjectName("saveAndCheckAction");
    m_checkAction->setShortcut(Qt::Key_F5);
    m_blueprintToolbar->addAction(m_checkAction);
    connect(m_checkAction, &QAction::triggered, this, [this] {
        if (isV2SemanticModified()) saveProject();
        else startV2Compile(V2CompileTrigger::UserCheck);
    });
    m_prepareOutputAction = m_fileMenu->addAction(tr("Prepare output folders..."));
    m_prepareOutputAction->setObjectName("prepareOutputAction");
    connect(m_prepareOutputAction, &QAction::triggered, this, &MainWindow::prepareOutputFolders);
    m_toolbarBuildAction = m_blueprintToolbar->addAction(tr("Build"));
    m_toolbarBuildAction->setObjectName(QStringLiteral("toolbarBuildAction"));
    m_runAction = new QAction(tr("Run..."), this);
    m_runAction->setObjectName("runGeneratedAction");
    m_stopAction = m_blueprintToolbar->addAction(tr("Stop"));
    m_stopAction->setObjectName("stopGeneratedAction");
    m_fileMenu->addAction(m_runAction);
    m_fileMenu->addAction(m_stopAction);
    m_toolbarExportAction = m_blueprintToolbar->addAction(tr("Export"));
    m_toolbarExportAction->setObjectName(QStringLiteral("toolbarExportAction"));

    m_editMenu = menuBar()->addMenu(tr("Edit"));
    m_editMenu->setObjectName(QStringLiteral("editMenu"));
    m_menuUndoAction = m_editMenu->addAction(tr("Undo"));
    m_menuUndoAction->setObjectName(QStringLiteral("menuUndoAction"));
    m_menuRedoAction = m_editMenu->addAction(tr("Redo"));
    m_menuRedoAction->setObjectName(QStringLiteral("menuRedoAction"));
    m_menuUndoAction->setShortcut(QKeySequence::Undo);
    m_menuRedoAction->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Y),
                                    QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)});
    connect(m_menuUndoAction, &QAction::triggered, m_v2View, &BlueprintV2View::requestUndo);
    connect(m_menuRedoAction, &QAction::triggered, m_v2View, &BlueprintV2View::requestRedo);

    m_blueprintToolbar->insertActions(m_checkAction, {m_menuUndoAction, m_menuRedoAction});
    m_blueprintToolbar->insertSeparator(m_checkAction);
    m_viewMenu = menuBar()->addMenu(tr("View"));
    m_viewMenu->setObjectName(QStringLiteral("viewMenu"));

    m_themeMenu = m_viewMenu->addMenu(tr("Theme"));
    m_themeMenu->setObjectName(QStringLiteral("themeMenu"));
    auto *themeGroup = new QActionGroup(this);
    themeGroup->setExclusive(true);
    m_lightThemeAction = m_themeMenu->addAction(tr("Light"));
    m_lightThemeAction->setObjectName(QStringLiteral("themeLightAction"));
    m_lightThemeAction->setCheckable(true);
    themeGroup->addAction(m_lightThemeAction);
    m_darkThemeAction = m_themeMenu->addAction(tr("Dark"));
    m_darkThemeAction->setObjectName(QStringLiteral("themeDarkAction"));
    m_darkThemeAction->setCheckable(true);
    themeGroup->addAction(m_darkThemeAction);
    connect(m_lightThemeAction, &QAction::triggered, this,
            [this] { applyTheme(EditorTheme::Theme::Light, true); });
    connect(m_darkThemeAction, &QAction::triggered, this,
            [this] { applyTheme(EditorTheme::Theme::Dark, true); });
    m_viewMenu->addSeparator();

    m_aiMenu = menuBar()->addMenu(tr("AI"));
    m_aiMenu->setObjectName(QStringLiteral("aiMenu"));
    m_aiSettingsAction = m_aiMenu->addAction(tr("AI Settings..."));
    m_aiSettingsAction->setObjectName(QStringLiteral("aiSettingsAction"));
    m_suggestBlueprintAction = m_aiMenu->addAction(tr("Describe a blueprint change..."));
    m_suggestBlueprintAction->setObjectName(QStringLiteral("suggestBlueprintAction"));
    m_v2View->setSuggestionAction(m_suggestBlueprintAction);
    connect(m_suggestBlueprintAction, &QAction::triggered, this, [this] { suggestBlueprintEdits(); });
    m_planAction = m_aiMenu->addAction(tr("Generation plan..."));
    m_planAction->setObjectName("generationPlanAction");
    connect(m_planAction, &QAction::triggered, this, [this] { showGenerationPlan(); });
    m_blueprintToolbar->insertAction(m_toolbarBuildAction, m_planAction);
    // Keep example reviews reachable even when the build dock is closed.
    const auto reviewAction = [this](const QString &name, const QString &node) {
        auto *action = new QAction(this);
        action->setObjectName(name + "Action");
        action->setVisible(false);
        m_aiMenu->insertAction(m_planAction, action);
        m_blueprintToolbar->insertAction(m_planAction, action);
        m_blueprintToolbar->widgetForAction(action)->setObjectName(name);
        connect(action, &QAction::triggered, this, [this, node] { resumeReview(node, true); });
        return action;
    };
    m_reviewCompute = reviewAction("reviewExampleCompute", "compute");
    m_reviewResult = reviewAction("reviewExampleResult", "result");
    m_generateAction = m_aiMenu->addAction(tr("Generate runtime module"));
    m_generateAction->setObjectName(QStringLiteral("generateSelectedNodeAction"));
    m_cancelGenerationAction = m_aiMenu->addAction(tr("Cancel generation"));
    m_cancelGenerationAction->setObjectName(QStringLiteral("cancelGenerationAction"));
    m_resumeReviewAction = m_aiMenu->addAction(tr("Resume review"));
    m_resumeReviewAction->setObjectName(QStringLiteral("resumeReviewAction"));
    m_blueprintToolbar->insertAction(m_toolbarBuildAction, m_generateAction);
    m_blueprintToolbar->widgetForAction(m_generateAction)->setProperty("role", "primary");
    m_blueprintToolbar->insertActions(m_toolbarBuildAction, {m_cancelGenerationAction, m_resumeReviewAction});
    m_blueprintToolbar->insertSeparator(m_toolbarBuildAction);
    m_nextStep = new QLabel(this);
    m_nextStep->setTextFormat(Qt::PlainText);
    m_nextStep->setObjectName("workflowNextStep");
    // Messages cover ordinary status bar widgets, so the next step is a permanent one.
    // A narrow window may shorten it. The tooltip keeps the full text.
    m_nextStep->setMinimumWidth(1);
    statusBar()->addPermanentWidget(m_nextStep);
    m_dismissNextStepButton = new QPushButton(QStringLiteral("×"), this);
    m_dismissNextStepButton->setObjectName(QStringLiteral("dismissNextStepButton"));
    m_dismissNextStepButton->setFlat(true);
    m_dismissNextStepButton->setAutoDefault(false);
    m_dismissNextStepButton->setCursor(Qt::PointingHandCursor);
    m_dismissNextStepButton->setToolTip(tr("Hide next step guidance"));
    m_dismissNextStepButton->setAccessibleName(tr("Hide next step guidance"));
    m_dismissNextStepButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(m_dismissNextStepButton, &QPushButton::clicked, this, [this] {
        setNextStepDismissed(true);
    });
    statusBar()->addPermanentWidget(m_dismissNextStepButton);
    m_generationStatus = new QLabel(this);
    m_generationStatus->setObjectName(QStringLiteral("generationStatus"));
    m_generationStatus->setTextFormat(Qt::PlainText);
    statusBar()->addPermanentWidget(m_generationStatus);

    // The commands explain in their tooltips why they are unavailable. Menus hide those by default.
    m_fileMenu->setToolTipsVisible(true);
    m_aiMenu->setToolTipsVisible(true);

    m_languageMenu = menuBar()->addMenu(tr("Language"));
    m_languageMenu->setObjectName(QStringLiteral("languageMenu"));
    auto *languageGroup = new QActionGroup(this);
    languageGroup->setExclusive(true);
    m_englishLanguageAction = m_languageMenu->addAction(tr("English"));
    m_englishLanguageAction->setObjectName(QStringLiteral("languageEnglishAction"));
    m_englishLanguageAction->setCheckable(true);
    languageGroup->addAction(m_englishLanguageAction);
    m_chineseLanguageAction = m_languageMenu->addAction(tr("Chinese"));
    m_chineseLanguageAction->setObjectName(QStringLiteral("languageChineseAction"));
    m_chineseLanguageAction->setCheckable(true);
    languageGroup->addAction(m_chineseLanguageAction);

    m_buildDock = new QDockWidget(tr("Build and export"), this);
    m_buildDock->setObjectName(QStringLiteral("buildExportDock"));
    auto *buildWidget = new QWidget(m_buildDock);
    auto *buildLayout = new QVBoxLayout(buildWidget);
    m_buildForm = new QFormLayout;
    m_workspacePathEdit = new QLineEdit(buildWidget);
    m_workspacePathEdit->setObjectName(QStringLiteral("workspacePathEdit"));
    m_workspacePathRow = new QWidget(buildWidget);
    auto *workspacePathLayout = new QHBoxLayout(m_workspacePathRow);
    workspacePathLayout->setContentsMargins(0, 0, 0, 0);
    workspacePathLayout->addWidget(m_workspacePathEdit);
    m_browseWorkspaceButton = new QPushButton(tr("Browse..."), m_workspacePathRow);
    m_browseWorkspaceButton->setObjectName(QStringLiteral("browseWorkspaceButton"));
    m_browseWorkspaceButton->setToolTip(tr("Choose an existing workspace directory"));
    workspacePathLayout->addWidget(m_browseWorkspaceButton);
    m_restoreWorkspaceButton = new QPushButton(tr("Restore original workspace"), m_workspacePathRow);
    m_restoreWorkspaceButton->setObjectName(QStringLiteral("restoreOriginalWorkspaceButton"));
    m_restoreWorkspaceButton->setToolTip(tr("Switch back to this project's original workspace without sending AI requests"));
    m_restoreWorkspaceButton->hide();
    workspacePathLayout->addWidget(m_restoreWorkspaceButton);
    connect(m_restoreWorkspaceButton, &QPushButton::clicked, this, &MainWindow::restoreOriginalWorkspace);
    auto *prepare = new QToolButton(m_workspacePathRow);
    prepare->setDefaultAction(m_prepareOutputAction);
    prepare->setToolButtonStyle(Qt::ToolButtonTextOnly);
    workspacePathLayout->addWidget(prepare);
    connect(m_browseWorkspaceButton, &QPushButton::clicked, this, &MainWindow::browseWorkspace);
    m_buildDirectoryEdit = new QLineEdit(buildWidget);
    m_buildDirectoryEdit->setObjectName(QStringLiteral("buildDirectoryEdit"));
    m_exportTargetEdit = new QLineEdit(buildWidget);
    m_exportTargetEdit->setObjectName(QStringLiteral("exportTargetEdit"));
    const auto directoryRow = [this, buildWidget](QLineEdit *edit, QPushButton *&browse) {
        auto *row = new QWidget(buildWidget);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(edit);
        browse = new QPushButton(tr("Browse..."), row);
        browse->setObjectName(edit->objectName() + QStringLiteral("Browse"));
        layout->addWidget(browse);
        connect(browse, &QPushButton::clicked, this, [this, edit] {
            const auto epoch = m_projectEpoch;
            const auto folder = QFileDialog::getExistingDirectory(
                this, edit == m_exportTargetEdit ? tr("Empty export directory") : tr("Build directory"),
                edit->text());
            if (epoch == m_projectEpoch && !folder.isEmpty()) edit->setText(folder);
        });
        return row;
    };
    const auto toolRow = [this, buildWidget](QLineEdit *edit, const QString &buttonName, bool directory) {
        auto *row = new QWidget(buildWidget);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(edit);
        auto *browse = new QPushButton(tr("Browse..."), row);
        browse->setObjectName(buttonName);
        layout->addWidget(browse);
        connect(browse, &QPushButton::clicked, this, [this, edit, directory] {
            const auto epoch = m_projectEpoch;
            const QString selected = directory
                ? QFileDialog::getExistingDirectory(this, tr("Select folder"), edit->text())
                : QFileDialog::getOpenFileName(this, tr("Select executable"), edit->text());
            if (epoch == m_projectEpoch && !selected.isEmpty()) edit->setText(selected);
        });
        return row;
    };
    auto *buildDirectoryRow = directoryRow(m_buildDirectoryEdit, m_browseBuild);
    m_newBuildDirectoryButton = new QPushButton(tr("New folder"), buildDirectoryRow);
    m_newBuildDirectoryButton->setObjectName(QStringLiteral("newBuildDirectoryButton"));
    buildDirectoryRow->layout()->addWidget(m_newBuildDirectoryButton);
    connect(m_newBuildDirectoryButton, &QPushButton::clicked, this, [this] {
        const auto suggested = recommendedBuildDirectory();
        if (!suggested.isEmpty()) m_buildDirectoryEdit->setText(suggested);
        else reportOutputIssue(m_buildDirectoryEdit, tr("Choose a new local build folder outside the project, workspace and export folder."));
    });
    m_cmakeExecutableEdit = new QLineEdit(QStringLiteral("cmake"), buildWidget);
    m_cmakeExecutableEdit->setObjectName(QStringLiteral("cmakeExecutableEdit"));
    m_configureArgumentsEdit = new QLineEdit(buildWidget);
    m_configureArgumentsEdit->setObjectName(QStringLiteral("cmakeConfigureArgumentsEdit"));
    m_configureArgumentsEdit->setPlaceholderText(tr("For example: -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.x/mingw_64"));
    m_buildForm->addRow(tr("Workspace root"), m_workspacePathRow);
    m_buildForm->addRow(tr("Build directory"), buildDirectoryRow);
    m_buildForm->addRow(tr("Empty export directory"), directoryRow(m_exportTargetEdit, m_browseExport));
    m_generatorEdit = new QLineEdit(buildWidget);
    m_generatorEdit->setObjectName("buildGeneratorEdit");
    m_generatorEdit->setPlaceholderText("Ninja");
    m_qtPrefixEdit = new QLineEdit(buildWidget);
    m_qtPrefixEdit->setObjectName("qtPrefixEdit");
    m_qtPrefixEdit->setPlaceholderText("C:/Qt/6.x/mingw_64");
    auto *qtRow = toolRow(m_qtPrefixEdit, QStringLiteral("browseQtButton"), true);
    m_buildForm->addRow(tr("Generator"), m_generatorEdit);
    m_buildForm->addRow(tr("Qt installation"), qtRow);
    m_buildConfigurationCombo = new QComboBox(buildWidget);
    m_buildConfigurationCombo->setObjectName(QStringLiteral("buildConfigurationCombo"));
    m_buildConfigurationCombo->setEditable(true);
    m_buildConfigurationCombo->addItems({QStringLiteral("Release"), QStringLiteral("Debug"),
                                         QStringLiteral("RelWithDebInfo"), QStringLiteral("MinSizeRel")});
    m_generatorPlatformEdit = new QLineEdit(buildWidget);
    m_generatorPlatformEdit->setObjectName(QStringLiteral("buildGeneratorPlatformEdit"));
    m_generatorPlatformEdit->setPlaceholderText(QStringLiteral("x64"));
    m_buildForm->addRow(tr("Build configuration"), m_buildConfigurationCombo);
    m_buildForm->addRow(tr("Generator platform"), m_generatorPlatformEdit);
    m_buildPresetCombo = new QComboBox(buildWidget);
    m_buildPresetCombo->setObjectName(QStringLiteral("buildPresetCombo"));
    m_detectBuildEnvironmentButton = new QPushButton(tr("Detect"), buildWidget);
    m_detectBuildEnvironmentButton->setObjectName(QStringLiteral("detectBuildEnvironmentButton"));
    auto *environmentRow = new QWidget(buildWidget);
    auto *environmentLayout = new QHBoxLayout(environmentRow);
    environmentLayout->setContentsMargins(0, 0, 0, 0);
    environmentLayout->addWidget(m_buildPresetCombo, 1);
    environmentLayout->addWidget(m_detectBuildEnvironmentButton);
    m_buildForm->addRow(tr("Detected toolchain"), environmentRow);
    m_buildEnvironmentStatus = new QLabel(buildWidget);
    m_buildEnvironmentStatus->setObjectName(QStringLiteral("buildEnvironmentStatus"));
    m_buildEnvironmentStatus->setTextFormat(Qt::PlainText);
    m_buildEnvironmentStatus->setWordWrap(true);
    m_buildEnvironmentStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_buildForm->addRow(tr("Environment status"), m_buildEnvironmentStatus);
    m_ninjaPathEdit = new QLineEdit(buildWidget);
    m_ninjaPathEdit->setObjectName(QStringLiteral("ninjaExecutableEdit"));
    m_mingwBinDirEdit = new QLineEdit(buildWidget);
    m_mingwBinDirEdit->setObjectName(QStringLiteral("mingwBinDirEdit"));
    m_vsInstallationPathEdit = new QLineEdit(buildWidget);
    m_vsInstallationPathEdit->setObjectName(QStringLiteral("vsInstallationPathEdit"));
    m_windeployqtEdit = new QLineEdit(buildWidget);
    m_windeployqtEdit->setObjectName(QStringLiteral("windeployqtEdit"));
    m_buildForm->addRow(tr("Ninja executable"), toolRow(m_ninjaPathEdit, QStringLiteral("browseNinjaButton"), false));
    m_buildForm->addRow(tr("MinGW bin"), toolRow(m_mingwBinDirEdit, QStringLiteral("browseMinGWButton"), true));
    m_buildForm->addRow(tr("Visual Studio"), toolRow(m_vsInstallationPathEdit, QStringLiteral("browseVsButton"), true));
    m_buildForm->addRow(tr("windeployqt"), toolRow(m_windeployqtEdit, QStringLiteral("browseWindeployqtButton"), false));
    m_deployTargetEdit = new QLineEdit(buildWidget);
    m_deployTargetEdit->setObjectName(QStringLiteral("deployTargetEdit"));
    m_deployTargetEdit->setPlaceholderText(tr("New or empty folder for the deployed application"));
    auto *deployRow = new QWidget(buildWidget);
    auto *deployLayout = new QHBoxLayout(deployRow);
    deployLayout->setContentsMargins(0, 0, 0, 0);
    deployLayout->addWidget(m_deployTargetEdit);
    m_browseDeploy = new QPushButton(tr("Browse..."), deployRow);
    m_browseDeploy->setObjectName(QStringLiteral("deployTargetEditBrowse"));
    deployLayout->addWidget(m_browseDeploy);
    m_deployProjectButton = new QPushButton(tr("Deploy runtime"), deployRow);
    m_deployProjectButton->setObjectName(QStringLiteral("deployProjectButton"));
    deployLayout->addWidget(m_deployProjectButton);
    connect(m_browseDeploy, &QPushButton::clicked, this, [this] {
        const auto epoch = m_projectEpoch;
        const auto folder = QFileDialog::getExistingDirectory(this, tr("New or empty deployment folder"), m_deployTargetEdit->text());
        if (epoch == m_projectEpoch && !folder.isEmpty()) m_deployTargetEdit->setText(folder);
    });
    connect(m_deployProjectButton, &QPushButton::clicked, this, [this] { deployApplication(); });
    m_buildForm->addRow(tr("Deploy folder"), deployRow);
    m_buildForm->addRow(tr("CMake executable"), toolRow(m_cmakeExecutableEdit, QStringLiteral("browseCmakeButton"), false));
    m_buildForm->addRow(tr("Configure arguments"), m_configureArgumentsEdit);
    auto *buildFormContents = new QWidget(buildWidget);
    m_buildForm->setContentsMargins(EditorTheme::SpaceSmall, 0, EditorTheme::SpaceSmall, 0);
    m_buildForm->setSpacing(EditorTheme::SpaceMedium);
    m_buildForm->setVerticalSpacing(2);
    m_buildForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    buildFormContents->setLayout(m_buildForm);
    m_buildFormScroll = new QScrollArea(buildWidget);
    m_buildFormScroll->setObjectName(QStringLiteral("buildFormScrollArea"));
    m_buildFormScroll->setWidgetResizable(true);
    m_buildFormScroll->setFrameShape(QFrame::NoFrame);
    m_buildFormScroll->setWidget(buildFormContents);
    buildLayout->setContentsMargins(EditorTheme::SpaceMedium, EditorTheme::SpaceSmall,
                                    EditorTheme::SpaceMedium, EditorTheme::SpaceSmall);
    buildLayout->setSpacing(2);
    auto *summaryRow = new QHBoxLayout;
    m_buildSummary = new QLabel(buildWidget);
    m_buildSummary->setObjectName("buildProjectSummary");
    m_buildSummary->setTextFormat(Qt::PlainText);
    // Keep the canvas height stable when the next step changes after an export.
    m_buildSummary->setWordWrap(false);
    m_buildSummary->setMinimumWidth(90);
    m_buildSummary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_openProjectFolder = new QPushButton(buildWidget);
    m_openProjectFolder->setObjectName("openProjectFolderButton");
    m_copyProjectPath = new QPushButton(buildWidget);
    m_copyProjectPath->setObjectName("copyProjectPathButton");
    const auto projectPath = [this] {
        const auto root = ProjectPaths::managedRoot(m_v2Directory);
        return root.isEmpty() ? m_v2Directory : root;
    };
    connect(m_openProjectFolder, &QPushButton::clicked, this, [projectPath] {
        const auto path = projectPath();
        if (QFileInfo(path).isDir()) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    });
    connect(m_copyProjectPath, &QPushButton::clicked, this, [projectPath] {
        QApplication::clipboard()->setText(QDir::toNativeSeparators(projectPath()));
    });
    summaryRow->addWidget(m_buildSummary, 1);
    summaryRow->addWidget(m_openProjectFolder);
    summaryRow->addWidget(m_copyProjectPath);
    m_copyBuildLog = new QPushButton(buildWidget);
    m_copyBuildLog->setObjectName("copyBuildLogButton");
    m_clearBuildLog = new QPushButton(buildWidget);
    m_clearBuildLog->setObjectName("clearBuildLogButton");
    summaryRow->addWidget(m_copyBuildLog);
    summaryRow->addWidget(m_clearBuildLog);
    buildLayout->addLayout(summaryRow);
    auto *buttons = new QHBoxLayout;
    m_buildProjectButton = new QPushButton(tr("Build"), buildWidget);
    m_buildProjectButton->setObjectName(QStringLiteral("buildProjectButton"));
    m_buildProjectButton->setProperty("role", "primary");
    m_buildAndRunProjectButton = new QPushButton(tr("Build and Run"), buildWidget);
    m_buildAndRunProjectButton->setObjectName(QStringLiteral("buildAndRunProjectButton"));
    m_exportProjectButton = new QPushButton(tr("Export"), buildWidget);
    m_exportProjectButton->setObjectName(QStringLiteral("exportProjectButton"));
    buttons->addWidget(m_buildProjectButton);
    buttons->addWidget(m_buildAndRunProjectButton);
    auto *run = new QToolButton(buildWidget);
    run->setObjectName("runProjectButton");
    run->setDefaultAction(m_runAction);
    run->setToolButtonStyle(Qt::ToolButtonTextOnly);
    buttons->addWidget(run);
    buttons->addWidget(m_exportProjectButton);
    m_diagnoseBuild = new QPushButton(tr("Diagnose build…"), buildWidget);
    m_diagnoseBuild->setObjectName("diagnoseBuildButton");
    m_diagnoseBuild->hide();
    buttons->addWidget(m_diagnoseBuild);
    connect(m_diagnoseBuild, &QPushButton::clicked, this, &MainWindow::showBuildDiagnostics);
    m_openBuildFolder = new QPushButton(buildWidget);
    m_openBuildFolder->setObjectName(QStringLiteral("openBuildFolderButton"));
    m_openBuildFolder->hide();
    buttons->addWidget(m_openBuildFolder);
    connect(m_openBuildFolder, &QPushButton::clicked, this, [this] {
        if (QFileInfo(m_lastBuildDirectory).isDir())
            QDesktopServices::openUrl(QUrl::fromLocalFile(m_lastBuildDirectory));
    });
    m_openExportFolder = new QPushButton(buildWidget);
    m_openExportFolder->setObjectName(QStringLiteral("openExportFolderButton"));
    m_openExportFolder->hide();
    m_openExportFolder->installEventFilter(new WorkflowGuidance::VisibilityRefreshFilter(
        [this] {
            if (m_v2Mode && m_generationController)
                updateGenerationUi();
        },
        m_openExportFolder));
    buttons->addWidget(m_openExportFolder);
    for (auto *field : {m_workspacePathEdit, m_exportTargetEdit})
        connect(field, &QLineEdit::textChanged, this, &MainWindow::clearCompletedExport);
    connect(m_openExportFolder, &QPushButton::clicked, this, [this] {
        if (m_lastExportIdentity.isEmpty()) return;
        const auto path = QDir::cleanPath(m_exportTargetEdit->text());
        if (!isSafeAbsoluteDirectory(path, true, tr("Export directory"), nullptr)
            || WorkspaceFilePolicy::entryIdentity(path) != m_lastExportIdentity) {
            clearCompletedExport();
            statusBar()->showMessage(tr("The exported folder has moved or changed. Check the export directory."));
            focusOutputField(m_exportTargetEdit);
            return;
        }
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
            statusBar()->showMessage(tr("Could not open the export folder. Copy the selected path to your file manager."));
            focusOutputField(m_exportTargetEdit);
        }
    });
    buttons->addStretch();
    m_advancedBuild = new QPushButton(buildWidget);
    m_advancedBuild->setObjectName(QStringLiteral("advancedBuildButton"));
    m_advancedBuild->setCheckable(true);
    buttons->addWidget(m_advancedBuild);
    buildLayout->addLayout(buttons);
    m_directoryPurposeLabel = new QLabel(WorkflowGuidance::directoryPurposeText(), buildFormContents);
    m_directoryPurposeLabel->setObjectName(QStringLiteral("directoryPurposeGuide"));
    m_directoryPurposeLabel->setTextFormat(Qt::PlainText);
    m_directoryPurposeLabel->setWordWrap(true);
    m_directoryPurposeLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_buildForm->insertRow(3, m_directoryPurposeLabel);
    m_buildLog = new QPlainTextEdit(buildWidget);
    m_buildLog->setObjectName(QStringLiteral("buildLog"));
    m_buildLog->setReadOnly(true);
    m_buildLog->setFont(EditorTheme::codeFont());
    m_buildLog->setMinimumHeight(m_buildLog->fontMetrics().lineSpacing() * 3 + EditorTheme::SpaceMedium);
    m_buildLog->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_buildLog->setPlaceholderText(tr("Configure, build, and export output appears here."));
    m_buildLog->setMaximumBlockCount(10000);
    m_logHighlight = new EditorChrome::LogHighlight(m_buildLog->document());
    connect(m_copyBuildLog, &QPushButton::clicked, this, [this] {
        if (!m_buildLog->document()->isEmpty())
            QApplication::clipboard()->setText(m_buildLog->toPlainText());
    });
    connect(m_clearBuildLog, &QPushButton::clicked, m_buildLog, &QPlainTextEdit::clear);

    auto *output = new BuildOutputSplitter(Qt::Horizontal, buildWidget);
    output->setObjectName("buildOutputSplitter");
    output->setChildrenCollapsible(false);
    output->addWidget(m_buildFormScroll);
    output->addWidget(m_buildLog);
    buildLayout->addWidget(output, 1);
    const auto widthKey = QStringLiteral("ui/buildFormWidthPercent");
    const int percent = QSettings().value(widthKey, 65).toInt();
    const int initial = percent >= 20 && percent <= 80 ? percent : 65;
    output->setSizes({initial * 10, (100 - initial) * 10});
    connect(output, &QSplitter::splitterMoved, this, [output, widthKey] {
        const auto sizes = output->sizes();
        if (sizes[0] && sizes[1])
            QSettings().setValue(widthKey, qBound(20, qRound(100.0 * sizes[0] / (sizes[0] + sizes[1])), 80));
    });
    m_buildFormScroll->hide();
    connect(m_advancedBuild, &QPushButton::toggled, this, [this](bool expanded) {
        m_buildFormScroll->setVisible(expanded);
        if (!expanded) m_buildFormScroll->verticalScrollBar()->setValue(0);
    });
    m_buildDock->setWidget(buildWidget);
    addDockWidget(Qt::BottomDockWidgetArea, m_buildDock);
    m_buildDock->hide();

    // The standalone workspace can still be built before opening a blueprint.
    m_blueprintToolbar->hide();
    connect(m_buildDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (!m_v2Mode) m_blueprintToolbar->setVisible(visible);
    });
    m_buildDockAction = m_buildDock->toggleViewAction();
    m_buildDockAction->setObjectName(QStringLiteral("buildExportDockAction"));
    m_viewMenu->addAction(m_buildDockAction);
    m_blueprintToolbar->addSeparator();
    m_blueprintToolbar->addAction(m_buildDockAction);
    using EditorTheme::Icon;
    using EditorChrome::tool;
    tool(m_blueprintToolbar, m_newV2Action, Icon::New);
    tool(m_blueprintToolbar, m_openV2Action, Icon::Open);
    m_saveProjectAction->setIcon(EditorTheme::icon(Icon::Save));
    tool(m_blueprintToolbar, m_menuUndoAction, Icon::Undo);
    tool(m_blueprintToolbar, m_menuRedoAction, Icon::Redo);
    tool(m_blueprintToolbar, m_checkAction, Icon::Check, true);
    // A plan always asks first. The adjacent single-module action can send a
    // request directly, so keep both labels and icons distinct.
    m_planAction->setIcon(P2GStyle::icon(P2GStyle::Icon::Todo));
    for (auto *action : {m_planAction, m_generateAction}) {
        if (auto *button = qobject_cast<QToolButton *>(m_blueprintToolbar->widgetForAction(action))) {
            if (action == m_planAction) button->setProperty("role", "quiet");
            button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        }
    }
    tool(m_blueprintToolbar, m_reviewCompute, Icon::Review, true);
    tool(m_blueprintToolbar, m_reviewResult, Icon::Review, true);
    m_generateAction->setIcon(P2GStyle::icon(P2GStyle::Icon::Generate, P2GStyle::Tone::OnPrimary));
    tool(m_blueprintToolbar, m_cancelGenerationAction, Icon::Stop);
    tool(m_blueprintToolbar, m_resumeReviewAction, Icon::History);
    tool(m_blueprintToolbar, m_toolbarBuildAction, Icon::Build, true);
    m_runAction->setIcon(EditorTheme::icon(Icon::Run));
    tool(m_blueprintToolbar, m_stopAction, Icon::Stop, true);
    tool(m_blueprintToolbar, m_toolbarExportAction, Icon::Export, true);
    tool(m_blueprintToolbar, m_buildDockAction, Icon::Settings);
    m_recentMenu->setIcon(EditorTheme::icon(Icon::History));
    m_saveProjectAsAction->setIcon(EditorTheme::icon(Icon::SaveAs));
    m_buildProjectButton->setIcon(P2GStyle::icon(P2GStyle::Icon::Build, P2GStyle::Tone::OnPrimary));
    m_exportProjectButton->setIcon(EditorTheme::icon(Icon::Export));
    m_advancedBuild->setIcon(EditorTheme::icon(Icon::Settings));
    m_workspaceDock = new QDockWidget(tr("Workspace Editor"), this);
    m_workspaceDock->setObjectName(QStringLiteral("workspaceEditorDock"));
    m_workspaceBrowser = new WorkspaceBrowserWidget(m_workspaceDock);
    m_beforeWorkspaceChange = [this](const QString &workspace, const QString &name, QString *error) {
        return snapshotProject(workspace, name, error);
    };
    m_workspaceDock->setWidget(m_workspaceBrowser);
    m_workspaceDock->installEventFilter(this);
    addDockWidget(Qt::BottomDockWidgetArea, m_workspaceDock, Qt::Vertical);
    m_workspaceDock->hide();
    m_workspaceDockAction = m_viewMenu->addAction(tr("Workspace Editor"));
    m_workspaceDockAction->setObjectName(QStringLiteral("workspaceEditorAction"));
    m_workspaceDockAction->setCheckable(true);
    connect(m_workspaceDockAction, &QAction::triggered, this, [this](bool visible) {
        if (visible) {
            if (!m_workspaceBrowser->setWorkspacePath(m_workspacePathEdit->text())) {
                m_workspaceDockAction->setChecked(false);
                return;
            }
            if (!m_workspaceBrowser->refresh()) {
                m_workspaceDockAction->setChecked(false);
                return;
            }
            m_workspaceDock->show();
        } else {
            if (!m_workspaceBrowser->requestCanDiscardChanges()) {
                m_workspaceDockAction->setChecked(true);
                return;
            }
            m_workspaceDock->hide();
        }
    });
    connect(m_workspaceDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        m_workspaceDockAction->setChecked(visible);
    });
    for (QWidget *control : {static_cast<QWidget *>(m_buildProjectButton),
                             static_cast<QWidget *>(m_browseWorkspaceButton),
                             m_blueprintToolbar->widgetForAction(m_toolbarBuildAction),
                             static_cast<QWidget *>(m_exportProjectButton),
                             m_blueprintToolbar->widgetForAction(m_toolbarExportAction)}) {
        if (control) control->installEventFilter(this);
    }
    installEventFilter(this);
    connect(m_workspacePathEdit, &QLineEdit::editingFinished, this, [this] {
        QWidget *focused = QApplication::focusWidget();
        const bool focusedOperation = focused == m_buildProjectButton
            || focused == m_browseWorkspaceButton
            || focused == m_blueprintToolbar->widgetForAction(m_toolbarBuildAction)
            || focused == m_exportProjectButton
            || focused == m_blueprintToolbar->widgetForAction(m_toolbarExportAction);
        if (m_workspaceOperationMousePressPending || m_workspaceOperationPreflightActive
            || (focusedOperation && (QApplication::mouseButtons() & Qt::LeftButton))) {
            m_deferredWorkspaceEdit = true;
            return;
        }
        applyWorkspacePathEdit();
    });
    m_nextStepDismissed = QSettings().value(QStringLiteral("ui/nextStepDismissed"), false).toBool();
    m_showNextStepAction = m_viewMenu->addAction(tr("Show next step guidance"));
    m_showNextStepAction->setObjectName(QStringLiteral("toggleNextStepGuidanceAction"));
    m_showNextStepAction->setCheckable(true);
    m_showNextStepAction->setChecked(!m_nextStepDismissed);
    connect(m_showNextStepAction, &QAction::toggled, this, [this](bool visible) {
        setNextStepDismissed(!visible);
    });
    m_guidanceDebounceTimer = new QTimer(this);
    m_guidanceDebounceTimer->setSingleShot(true);
    m_guidanceDebounceTimer->setInterval(180);
    connect(m_guidanceDebounceTimer, &QTimer::timeout, this, [this] {
        m_guidanceInspectNow = true;
        updateGenerationUi();
        m_guidanceInspectNow = false;
    });
    m_viewMenu->addSeparator();
    m_resetLayoutAction = m_viewMenu->addAction(tr("Reset Layout"));
    m_resetLayoutAction->setObjectName(QStringLiteral("resetLayoutAction"));

    m_buildService = new BuildService(this);
    m_runtime = new RuntimeLauncher(this);
    m_deployService = new BuildDeployService(this);
    connect(m_deployService, &BuildDeployService::standardOutput, this, &MainWindow::appendBuildLog);
    connect(m_deployService, &BuildDeployService::standardError, this, &MainWindow::appendBuildLog);
    connect(m_deployService, &BuildDeployService::finished, this, [this](const DeployResult &result) {
        if (result.success) {
            const auto message = tr("Qt runtime deployed to %1. Keep the Qt license notices with the deployed files.\n")
                .arg(QDir::toNativeSeparators(result.targetDirectory));
            appendBuildLog(message);
            statusBar()->showMessage(message.trimmed());
        } else {
            appendBuildLog(tr("Deployment failed: %1\n").arg(result.error));
            statusBar()->showMessage(result.error);
            focusOutputField(m_deployTargetEdit);
        }
        updateModePermissions();
    });
    connect(m_detectBuildEnvironmentButton, &QPushButton::clicked, this, [this] { detectBuildEnvironment(); });
    connect(m_buildPresetCombo, qOverload<int>(&QComboBox::activated), this, [this](int) { applySelectedBuildPreset(); });
    for (auto *field : {m_workspacePathEdit, m_buildDirectoryEdit, m_generatorEdit, m_qtPrefixEdit, m_cmakeExecutableEdit, m_configureArgumentsEdit,
                        m_generatorPlatformEdit, m_ninjaPathEdit, m_mingwBinDirEdit, m_vsInstallationPathEdit, m_windeployqtEdit})
        connect(field, &QLineEdit::textChanged, this, [this, field] {
            if (!m_applyingBuildPreset && !m_selectedPresetId.isEmpty()
                && (field == m_generatorEdit || field == m_qtPrefixEdit || field == m_generatorPlatformEdit
                    || field == m_ninjaPathEdit || field == m_mingwBinDirEdit || field == m_vsInstallationPathEdit)) {
                m_selectedPresetId.clear();
                if (m_buildPresetCombo) {
                    const QSignalBlocker blocked(m_buildPresetCombo);
                    m_buildPresetCombo->setCurrentIndex(-1);
                }
            }
            const bool wasPreparing = m_buildEnvironmentPreparing;
            const bool hadBuild = m_failedBuild || !m_runtime->executablePath().isEmpty() || !m_runtime->unavailableReason().isEmpty();
            invalidateBuild();
            if (wasPreparing) updateModePermissions();
            else if (hadBuild) updateGenerationUi();
        });
    connect(m_buildConfigurationCombo, &QComboBox::currentTextChanged, this, [this] {
        const bool wasPreparing = m_buildEnvironmentPreparing;
        const bool hadBuild = m_failedBuild || !m_runtime->executablePath().isEmpty() || !m_runtime->unavailableReason().isEmpty();
        invalidateBuild();
        if (wasPreparing) updateModePermissions();
        else if (hadBuild) updateGenerationUi();
    });
    connect(m_runAction, &QAction::triggered, this, &MainWindow::runApplication);
    connect(m_stopAction, &QAction::triggered, m_runtime, &RuntimeLauncher::stop);
    connect(m_runtime, &RuntimeLauncher::standardOutput, this, &MainWindow::appendBuildLog);
    connect(m_runtime, &RuntimeLauncher::standardError, this, &MainWindow::appendBuildLog);
    connect(m_runtime, &RuntimeLauncher::finished, this,
            [this](int code, bool crashed, bool stopped, const QString &error) {
        if (!error.isEmpty()) appendBuildLog(error + '\n');
        else if (stopped) appendBuildLog(tr("Application stopped.\n"));
        else if (crashed) appendBuildLog(tr("Application crashed.\n"));
        else appendBuildLog(tr("Application exited with code %1.\n").arg(code));
        updateModePermissions();
    });
    m_generationController = factory ? new GenerationController(std::move(factory), this)
                                     : new GenerationController(this);
    m_generationController->setObjectName(QStringLiteral("generationController"));

    m_generationProgressDock = new QDockWidget(this);
    m_generationProgressDock->setObjectName(QStringLiteral("generationProgressDock"));
    m_generationProgressDock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    m_generationProgressDock->setTitleBarWidget(new QWidget(m_generationProgressDock));
    m_generationProgress = new GenerationProgressWidget(m_generationProgressDock);
    m_generationProgressDock->setWidget(m_generationProgress);
    // setupOutputPanel hosts this progress display in the shared bottom dock.
    m_generationProgressDock->hide();

    connect(m_generationProgress, &GenerationProgressWidget::cancelRequested,
            this, &MainWindow::cancelGeneration);
    connect(m_generationProgress, &GenerationProgressWidget::stopFollowingRequested,
            this, &MainWindow::stopFollowingGeneration);
    connect(m_generationProgress, &GenerationProgressWidget::retryRequested,
            this, &MainWindow::retryLastGeneration);
    connect(m_generationProgress, &GenerationProgressWidget::resumeReviewRequested,
            this, [this] {
        const QString targetNode = m_firstPendingNodeId.isEmpty() ? m_generationNodeId
                                                                  : m_firstPendingNodeId;
        if (!targetNode.isEmpty())
            resumeReview(targetNode);
    });
    connect(m_generationProgress, &GenerationProgressWidget::dismissRequested,
            this, [this] {
        m_generationProgressDismissed = true;
        updateGenerationProgressUi();
    });

    connect(m_generateAction, &QAction::triggered, this, &MainWindow::startGeneration);
    connect(m_cancelGenerationAction, &QAction::triggered,
            this, &MainWindow::cancelGeneration);
    connect(m_resumeReviewAction, &QAction::triggered, this, [this] {
        if (m_reviewDialog) showWorkbenchReview();
        else resumeReview();
    });
    connect(m_generationController, &GenerationController::transferProgress,
            m_generationProgress, &GenerationProgressWidget::setTransferProgress);
    connect(m_generationController, &GenerationController::phaseChanged,
            this, [this](GenerationController::Phase phase, const QString &nodeId,
                         const QString &model) {
        if (!nodeId.isEmpty())
            m_generationNodeId = nodeId;
        if (!model.isEmpty())
            m_generationActiveModel = model;
        m_generationLastDispatched = m_generationController->wasRequestDispatched();
        m_generationUiPhase = phase;
        if (phase == GenerationController::Phase::Preparing)
            m_generationLastFromCache = false;
        if (phase != GenerationController::Phase::Idle)
            m_generationProgressDismissed = false;
        if (phase == GenerationController::Phase::Failed) {
            m_generationProgressDetail = m_generationController->errorMessage();
        } else if (phase == GenerationController::Phase::Cancelled) {
            m_generationProgressDetail = tr("Generation cancelled.");
        } else if (phase == GenerationController::Phase::Preparing
                   || phase == GenerationController::Phase::Composing
                   || phase == GenerationController::Phase::Waiting
                   || phase == GenerationController::Phase::Parsing
                   || phase == GenerationController::Phase::Validating) {
            m_generationProgressDetail.clear();
        } else if (phase == GenerationController::Phase::Reviewing) {
            m_generationLastFromCache = false;
        }
        updateGenerationProgressUi();
    });
    connect(m_generationController, &GenerationController::stateChanged,
            this, [this](GenerationController::State state) {
        if (state == GenerationController::State::Failed || state == GenerationController::State::Cancelled)
            m_plan.reset();
        if (m_reviewRegenerating) {
            if (state == GenerationController::State::Failed) {
                m_reviewRegenerating = false;
                if (m_reviewDialog) {
                    m_reviewDialog->handleRegenerationFailed(m_generationController->errorMessage());
                }
            } else if (state == GenerationController::State::Cancelled) {
                m_reviewRegenerating = false;
                if (m_reviewDialog) {
                    m_reviewDialog->handleRegenerationCancelled();
                }
            } else if (state == GenerationController::State::Idle) {
                m_reviewRegenerating = false;
            }
        } else if (m_v2Mode && state != GenerationController::State::Generating
                   && state != GenerationController::State::Success) {
            m_v2ActiveGeneration.reset();
            updateV2BlueprintWatcher();
        }
        updateGenerationUi();
        showValidationDiagnostics();
    });
    connect(m_generationController, &GenerationController::candidateReady, this,
            [this](const CandidateBatch &batch) {
        if (!m_v2Mode || !m_v2ActiveGeneration || batch.mode != ProjectScaffolder::Mode::LinearRuntime) {
            return;
        }
        const auto session = *m_v2ActiveGeneration;
        m_v2ActiveGeneration.reset();
        QString invalidReason;
        if (normalizedProjectDirectory(batch.workspace) != session.workspace) {
            invalidReason = tr("Blueprint generation context became stale before review.");
        } else {
            verifyV2SessionContext(session, &invalidReason, /*invalidateOnFailure=*/false);
        }
        if (!invalidReason.isEmpty()) {
            invalidateV2GenerationContext(invalidReason, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        QString reviewError;
        // The controller already committed this review atomically with the
        // candidate. A different window may have superseded it since then.
        auto reviewSession = ReviewStore::loadLatest(batch.workspace, batch.result.nodeId, &reviewError);
        const auto identity = v2ReviewSourceIdentity(session.sourceSha256, session.documentSha256,
                                                     session.coreIrSha256, session.unitIrSha256);
        if (!reviewSession || reviewSession->id != batch.generationId || reviewSession->sourceIdentity != identity
            || reviewSession->versions.isEmpty() || reviewSession->versions.last().generationId != batch.generationId) {
            if (reviewError.isEmpty()) reviewError = tr("Blueprint generation context became stale before review.");
            m_plan.reset();
            const QString message = tr("Cannot open review session: %1").arg(reviewError);
            m_v2LastGenerationError = message;
            m_generationUiPhase = GenerationController::Phase::Failed;
            m_generationProgressDetail = message;
            m_generationProgressDismissed = false;
            statusBar()->showMessage(message);
            if (m_v2View) {
                m_v2View->setOperationStatus(message);
            }
            updateV2BlueprintWatcher();
            updateGenerationUi();
            return;
        }
        openReviewDialog(m_generationSnapshot, batch.workspace, batch.mode,
                         std::move(*reviewSession), session);
    });
    connect(m_generationController, &GenerationController::candidateRegenerated, this,
            [this](const CandidateBatch &batch) {
        const bool wasRegenerating = m_reviewRegenerating;
        m_reviewRegenerating = false;
        if (!wasRegenerating || !m_reviewDialog) {
            updateGenerationUi();
            return;
        }
        if (!m_v2Mode || !m_v2ReviewContext || batch.mode != ProjectScaffolder::Mode::LinearRuntime) {
            updateGenerationUi();
            return;
        }
        QString invalidReason;
        if (normalizedProjectDirectory(batch.workspace) != m_v2ReviewContext->workspace) {
            invalidReason = tr("Blueprint generation context became stale before review.");
        } else {
            verifyV2SessionContext(*m_v2ReviewContext, &invalidReason, /*invalidateOnFailure=*/false);
        }
        if (!invalidReason.isEmpty()) {
            invalidateV2GenerationContext(invalidReason, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            if (m_reviewDialog && m_reviewDialog->isRegenerating()) {
                m_reviewDialog->handleRegenerationFailed(invalidReason);
            }
            return;
        }
        m_reviewDialog->handleRegenerationSucceeded(batch);
        updateGenerationUi();
    });
    connect(m_workspacePathEdit, &QLineEdit::textChanged,
            this, &MainWindow::invalidateGenerationContext);
    connect(m_englishLanguageAction, &QAction::triggered, this,
            [this] { setLanguage(QStringLiteral("en")); });
    connect(m_chineseLanguageAction, &QAction::triggered, this,
            [this] { setLanguage(QStringLiteral("zh_CN")); });
    connect(m_aiSettingsAction, &QAction::triggered, this, [this] {
        if (!m_v2Operation.isEmpty() || isOfflineContext(m_workspacePathEdit->text())) return;
        AiSettingsDialog dialog(this);
        dialog.exec();
        updateGenerationUi();
    });
    connect(m_buildProjectButton, &QPushButton::clicked, this, [this] { startBuild(); });
    connect(m_buildAndRunProjectButton, &QPushButton::clicked, this, [this] { startBuildAndRun(); });
    connect(m_exportProjectButton, &QPushButton::clicked, this, [this] { exportProject(); });
    connect(m_toolbarBuildAction, &QAction::triggered, this, [this] { startBuild(); });
    connect(m_toolbarExportAction, &QAction::triggered, this, [this] { exportProject(); });
    connect(m_resetLayoutAction, &QAction::triggered, this, [this] { resetWindowLayout(); });
    connect(m_buildService, &BuildService::standardOutput, this,
            [this](BuildStage, const QString &text) { appendBuildLog(text); });
    connect(m_buildService, &BuildService::standardError, this,
            [this](BuildStage stage, const QString &text) {
                appendBuildLog(QStringLiteral("[%1 stderr]\n%2").arg(buildStageName(stage), text));
            });
    connect(m_buildService, &BuildService::stageFinished, this,
            [this](BuildStage stage, int exitCode) {
                appendBuildLog(tr("[%1] exit code %2\n").arg(buildStageName(stage)).arg(exitCode));
            });
    connect(m_buildService, &BuildService::finished, this, [this](const BuildResult &result) {
        const bool runAfterBuild = m_runAfterBuild;
        m_runAfterBuild = false;
        bool canRunNow = false;
        if (m_pendingBuild && result.success) {
            m_runtime->setTrustedEnvironment(currentTrustedSnapshot(), m_qtPrefixEdit->text());
            QString error;
            if (!m_runtime->recordBuild(*m_pendingBuild, result, &error)) {
                appendBuildLog(tr("Run unavailable: %1\n").arg(error));
            } else {
                canRunNow = runAfterBuild;
            }
        }
        m_pendingBuild.reset();
        updateModePermissions();
        m_openBuildFolder->setVisible(result.success && !m_lastBuildDirectory.isEmpty());
        if (result.success) {
            appendBuildLog(tr("Build finished successfully.\n"));
            if (canRunNow)
                runApplication();
        } else {
            reportBuildFailure(result);
        }
    });
    setupWorkbench();
    setupOutputPanel();
    const QString savedLanguage = QSettings().value(QStringLiteral("ui/language"),
                                                     QStringLiteral("en")).toString();
    if (!applyLanguage(savedLanguage, false)) {
        applyLanguage(QStringLiteral("en"), false);
    }

    const QString savedTheme = QSettings().value(QStringLiteral("ui/theme"),
                                                 QStringLiteral("light")).toString();
    const EditorTheme::Theme restoredTheme = savedTheme == QStringLiteral("dark")
                                                 ? EditorTheme::Theme::Dark
                                                 : EditorTheme::Theme::Light;
    applyTheme(restoredTheme, false);
    m_v2View->clearDocument();
    updateModePermissions();
    updateProjectTitle();
}

MainWindow::~MainWindow()
{
    // QMainWindow can hide its docks after our data members are gone.
    // Disconnect their visibility callbacks while both sides still exist.
    QObject::disconnect(m_buildDock, nullptr, this, nullptr);
    QObject::disconnect(m_workspaceDock, nullptr, this, nullptr);
    shutdownOutputPanel();
    ++m_buildEnvironmentRequestId;
    ++m_detectRequestId;
    m_buildEnvironmentPreparing = false;
    m_detectInFlight = false;
    m_exportInFlight = false;
    if (m_buildService) QObject::disconnect(m_buildService, nullptr, this, nullptr);
    if (m_deployService) QObject::disconnect(m_deployService, nullptr, this, nullptr);
    QObject::disconnect(m_runtime, nullptr, this, nullptr);
    waitForBackgroundThreads();
    clearV2BlueprintWatcher();
    cancelV2Catalog();
    cancelV2Compile();
    cancelV2Load();
    if (m_reviewDialog)
        QObject::disconnect(m_reviewDialog, nullptr, this, nullptr);
    QObject::disconnect(m_generationController, nullptr, this, nullptr);
    qApp->removeTranslator(&m_translator);
}

bool MainWindow::isBackgroundBuildBusy() const
{
    return m_buildService->isRunning() || m_runtime->isRunning()
        || m_exportInFlight || (m_deployService && m_deployService->isRunning())
        || m_buildEnvironmentPreparing || m_detectInFlight;
}

void MainWindow::trackBackgroundThread(QThread *worker)
{
    if (!worker) return;
    m_backgroundThreads.removeAll(QPointer<QThread>{});
    m_backgroundThreads.append(worker);
    const QPointer<QThread> tracked(worker);
    connect(worker, &QThread::finished, this, [this, tracked] {
        m_backgroundThreads.removeAll(tracked);
        m_backgroundThreads.removeAll(QPointer<QThread>{});
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
}

void MainWindow::waitForBackgroundThreads()
{
    const auto threads = m_backgroundThreads;
    m_backgroundThreads.clear();
    for (const QPointer<QThread> &worker : threads) {
        if (!worker) continue;
        worker->disconnect(this);
        worker->requestInterruption();
        if (worker->isRunning())
            worker->wait();
        delete worker.data();
    }
}

namespace {
QString projectHint(const QString &code, const QString &secondary = {})
{
    return WorkflowGuidance::errorHint(code, secondary);
}

// A misplaced page also leaves its inputs unconnected. Name the cause, not the consequence.
QString checkFailureCode(const QJsonObject &result)
{
    for (const auto &value : result["diagnostics"].toArray()) {
        const auto code = value.toObject()["code"].toString();
        if (code.startsWith("QT_UI_PAGE")) return code;
    }
    return result["code"].toString();
}

QString v2FailureDetail(const QJsonObject &reply, const QString &error, bool technical = false)
{
    const auto result = reply["result"].toObject();
    const auto diagnostics = result["diagnostics"].toArray();
    QString text = error;
    if (!technical && (result.contains("code") || !diagnostics.isEmpty())) {
        const auto first = diagnostics.isEmpty() ? QJsonObject{} : diagnostics.first().toObject();
        text = projectHint(result["code"].toString(), first["code"].toString());
    } else {
        if (result.contains("code"))
            text += "\n" + result["code"].toString() + ": " + result["message"].toString();
        for (const auto &value : diagnostics) {
            const auto d = value.toObject();
            text += "\n" + d["path"].toString() + " " + d["code"].toString() + ": " + d["message"].toString();
        }
    }
    if (result["cleanupFailed"].toBool())
        text += "\n" + MainWindow::tr("Cleanup failed; inspect retained staging file: %1").arg(result["retainedTempPath"].toString());
    return text.trimmed();
}
QSet<QString> deletedLayoutNodes(const QJsonObject &baseline, const QJsonObject &draft)
{
    // A missing exported position can also mean an ambiguous ID. Check both
    // documents, and only protect unique baseline IDs absent from the draft.
    QHash<QString, int> counts;
    for (const auto &node : baseline["readResult"].toObject()["nodes"].toArray())
        ++counts[node.toObject()["nodeId"].toString()];
    for (const auto &node : draft["readResult"].toObject()["nodes"].toArray())
        counts.remove(node.toObject()["nodeId"].toString());
    QSet<QString> deleted;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
        if (!it.key().isEmpty() && it.value() == 1) deleted.insert(it.key());
    return deleted;
}

struct SingleV2UnitInfo {
    QString unitId;
    QString targetId;
};
SingleV2UnitInfo singleV2UnitInfo(const QJsonObject &readResult) {
    const QJsonArray units = readResult.value(QStringLiteral("document")).toObject()
                                 .value(QStringLiteral("units")).toArray();
    if (units.size() != 1)
        return {};
    const QJsonObject unit = units.at(0).toObject();
    return {unit.value(QStringLiteral("id")).toString(),
            unit.value(QStringLiteral("targetId")).toString()};
}
QString singleV2UnitId(const QJsonObject &readResult) {
    return singleV2UnitInfo(readResult).unitId;
}
QJsonArray filterV2CatalogNodesForTarget(const QJsonArray &nodes, const QString &targetId) {
    if (targetId.isEmpty())
        return {};
    QJsonArray filtered;
    for (const QJsonValue &entry : nodes) {
        const QJsonObject node = entry.toObject();
        const QJsonArray targets = node.value(QStringLiteral("supportedTargets")).toArray();
        for (const QJsonValue &supported : targets) {
            if (supported.toString() == targetId) {
                filtered.append(node);
                break;
            }
        }
    }
    return filtered;
}
}
bool MainWindow::isV2WriteInFlight() const {
    return m_v2Operation == QLatin1String("save")
        || m_v2Operation == QLatin1String("save-as")
        || m_v2Operation == QLatin1String("create");
}
void MainWindow::cancelV2Load() {
    if (isV2WriteInFlight()) return;
    ++m_v2LoadSerial;
    m_pendingExample = {};
    m_pendingV2Directory.clear();
    m_pendingV2SaveSourceText.clear();
    m_pendingV2SaveExpectedSha256.clear();
    m_pendingV2SaveAsDirectory.clear();
    m_pendingV2SaveAsSourceText.clear();
    m_pendingV2SaveAsExpectedSha256.clear();
    m_v2PendingPreview = {};
    m_pendingV2StrictLibrary = false;
    m_pendingV2ReadOnlyFallback = false;
    m_v2Operation.clear();
    if (m_v2Reader) m_v2Reader->cancel();
}
void MainWindow::cancelV2Compile() {
    ++m_v2CompileSerial;
    m_v2PendingCompile.reset();
    if (m_v2Compiler) m_v2Compiler->cancel();
}
void MainWindow::cancelV2Catalog() {
    ++m_v2CatalogSerial;
    m_v2PendingCatalog.reset();
    if (m_v2CatalogReader) m_v2CatalogReader->cancel();
}
void MainWindow::startV2Catalog() {
    if (!m_v2Mode || !m_v2CatalogReader)
        return;
    cancelV2Catalog();
    const SingleV2UnitInfo unit = singleV2UnitInfo(m_v2Accepted.value(QStringLiteral("readResult")).toObject());
    if (unit.unitId.isEmpty() || unit.targetId.isEmpty()) {
        m_v2CatalogNodes = {};
        if (m_v2View) m_v2View->setEditorCatalog({}, {});
        return;
    }
    PendingV2Catalog pending;
    pending.catalogSerial = ++m_v2CatalogSerial;
    pending.projectEpoch = m_projectEpoch;
    pending.documentEpoch = m_v2DocumentEpoch;
    pending.directory = m_v2Directory;
    pending.unitId = unit.unitId;
    pending.targetId = unit.targetId;
    pending.registry = m_v2Registry;
    m_v2PendingCatalog = pending;
    m_v2CatalogReader->catalog(pending.registry);
}
void MainWindow::finishV2Catalog(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome) {
    const auto pending = std::move(m_v2PendingCatalog);
    m_v2PendingCatalog.reset();
    if (!pending)
        return;
    const SingleV2UnitInfo currentUnit = singleV2UnitInfo(m_v2Accepted.value(QStringLiteral("readResult")).toObject());
    if (!m_v2Mode
        || pending->catalogSerial != m_v2CatalogSerial
        || pending->projectEpoch != m_projectEpoch
        || pending->documentEpoch != m_v2DocumentEpoch
        || pending->directory != m_v2Directory
        || pending->registry != m_v2Registry
        || pending->unitId != currentUnit.unitId
        || pending->targetId != currentUnit.targetId) {
        return;
    }
    if (error.isEmpty() && outcome == BlueprintV2TransportOutcome::Reply) {
        const QJsonObject result = reply.value(QStringLiteral("result")).toObject();
        if (result.value(QStringLiteral("status")).toString() == QLatin1String("catalog")
            && result.value(QStringLiteral("nodes")).isArray()
            && !currentUnit.unitId.isEmpty() && !currentUnit.targetId.isEmpty()) {
            m_v2CatalogNodes = filterV2CatalogNodesForTarget(
                result.value(QStringLiteral("nodes")).toArray(), currentUnit.targetId);
            if (m_v2View) m_v2View->setEditorCatalog(m_v2CatalogNodes, currentUnit.unitId, pending->registry);
            emit v2CatalogFinished(true);
            return;
        }
    }
    m_v2CatalogNodes = {};
    if (m_v2View) m_v2View->setEditorCatalog({}, currentUnit.unitId);
    emit v2CatalogFinished(false);
}
bool MainWindow::isV2LayoutModified() const {
    // The canvas publishes a single layoutChanged on release. During the drag
    // its live state also matters when a background check refreshes the UI.
    return m_v2Mode && (m_v2LayoutDirty || (m_v2View && m_v2View->isLayoutModified()));
}
bool MainWindow::canUndoV2() const {
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog)
        return false;
    const bool semanticWritable = m_v2Baseline.value(QStringLiteral("writable")).toBool() && !m_v2Uncertain;
    if (!m_v2UndoTimeline.isEmpty()) {
        for (qsizetype i = m_v2UndoTimeline.size() - 1; i >= 0; --i) {
            if (m_v2UndoTimeline.at(i) == V2UndoKind::Layout) {
                if (m_v2View && m_v2View->canUndoLayoutMove())
                    return true;
                continue;
            }
            return semanticWritable && m_v2History.canUndo();
        }
        return false;
    }
    return semanticWritable && m_v2History.canUndo();
}
bool MainWindow::canRedoV2() const {
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog)
        return false;
    const bool semanticWritable = m_v2Baseline.value(QStringLiteral("writable")).toBool() && !m_v2Uncertain;
    if (!m_v2RedoTimeline.isEmpty()) {
        if (m_v2RedoTimeline.constLast() == V2UndoKind::Layout) {
            return m_v2View && m_v2View->canRedoLayoutMove();
        }
        return semanticWritable && m_v2History.canRedo();
    }
    return false;
}
QString MainWindow::v2AcceptedSourceText() const {
    if (!m_v2Mode)
        return {};
    return m_v2Accepted.value(QStringLiteral("readResult")).toObject()
        .value(QStringLiteral("sourceText")).toString();
}
// Semantic snapshots and canvas moves share one undo order. Evict matching
// markers when the snapshot cache drops old entries, then end both redo branches.
void MainWindow::pushV2SemanticHistory(const QJsonObject &reply, const QJsonArray &edits)
{
    m_v2History.push(reply, edits);
    m_v2UndoTimeline.push_back(V2UndoKind::Semantic);
    auto semanticCount = std::count(m_v2UndoTimeline.cbegin(), m_v2UndoTimeline.cend(), V2UndoKind::Semantic);
    while (semanticCount > m_v2History.currentIndex()) {
        const auto oldest = m_v2UndoTimeline.indexOf(V2UndoKind::Semantic);
        if (oldest < 0) break;
        m_v2UndoTimeline.removeAt(oldest);
        --semanticCount;
    }
    m_v2RedoTimeline.clear();
    if (m_v2View) m_v2View->clearLayoutMoveRedo();
}

void MainWindow::applyV2HistoryState(const QJsonObject &reply, const QJsonArray &edits) {
    m_v2Accepted = reply;
    m_v2Edits = edits;
    m_v2EditorError.clear();
    invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
    {
        const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
        if (m_v2View) {
            m_v2View->setReply(reply.value(QStringLiteral("readResult")).toObject());
            // Undo can restore the last drag, while the saved layout still
            // holds the position from before that drag.
            if (m_v2LayoutStore->hasRetainedPositions()
                && m_v2LayoutStore->restoredPositionChanged(m_v2View->exportLayout())) {
                m_v2LayoutDirty = true;
                m_v2View->setLayoutModified(true);
            }
            m_v2View->setOperationStatus({});
        }
    }
    updateModePermissions();
    updateProjectTitle();
    if (m_v2Mode && !isV2SemanticModified() && !m_v2Uncertain
        && m_v2Operation.isEmpty() && !m_v2Dialog && m_v2CompileState == V2CompileState::None) {
        startV2Compile(V2CompileTrigger::LoadOrRestore);
    }
}
void MainWindow::undoV2() {
    if (!canUndoV2())
        return;
    while (!m_v2UndoTimeline.isEmpty()
           && m_v2UndoTimeline.constLast() == V2UndoKind::Layout
           && !(m_v2View && m_v2View->canUndoLayoutMove())) {
        m_v2UndoTimeline.removeLast();
    }
    if (!m_v2UndoTimeline.isEmpty() && m_v2UndoTimeline.constLast() == V2UndoKind::Layout) {
        m_v2UndoTimeline.removeLast();
        if (m_v2View && m_v2View->undoLayoutMove()) {
            m_v2RedoTimeline.push_back(V2UndoKind::Layout);
            ++m_v2InteractionEpoch;
            m_v2LayoutDirty = m_v2View->isLayoutModified();
            updateV2LayoutUi();
            updateProjectTitle();
            updateModePermissions();
        } else {
            updateModePermissions();
        }
        return;
    }
    ++m_v2InteractionEpoch;
    if (!m_v2UndoTimeline.isEmpty() && m_v2UndoTimeline.constLast() == V2UndoKind::Semantic) {
        m_v2UndoTimeline.removeLast();
    }
    m_v2RedoTimeline.push_back(V2UndoKind::Semantic);
    const auto snapshot = m_v2History.undo();
    applyV2HistoryState(snapshot.acceptedReply, snapshot.editsFromBaseline);
}
void MainWindow::redoV2() {
    if (!canRedoV2())
        return;
    if (m_v2RedoTimeline.constLast() == V2UndoKind::Layout) {
        m_v2RedoTimeline.removeLast();
        if (m_v2View && m_v2View->redoLayoutMove()) {
            m_v2UndoTimeline.push_back(V2UndoKind::Layout);
            ++m_v2InteractionEpoch;
            m_v2LayoutDirty = m_v2View->isLayoutModified();
            updateV2LayoutUi();
            updateProjectTitle();
            updateModePermissions();
        } else {
            updateModePermissions();
        }
        return;
    }
    ++m_v2InteractionEpoch;
    m_v2RedoTimeline.removeLast();
    m_v2UndoTimeline.push_back(V2UndoKind::Semantic);
    const auto snapshot = m_v2History.redo();
    applyV2HistoryState(snapshot.acceptedReply, snapshot.editsFromBaseline);
}
void MainWindow::requestV2TopologyEdits(const QJsonArray &edits) {
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog || m_v2Uncertain
        || !m_v2Baseline.value(QStringLiteral("writable")).toBool() || edits.isEmpty()) {
        if (m_v2Operation.isEmpty() && !edits.isEmpty()) {
            updateModePermissions();
        }
        return;
    }
    if (singleV2UnitId(m_v2Accepted.value(QStringLiteral("readResult")).toObject()).isEmpty()) {
        m_v2EditorError = tr("Topology editing is only supported for single-unit blueprint projects.");
        statusBar()->showMessage(m_v2EditorError);
        if (m_v2View) m_v2View->setOperationStatus(m_v2EditorError);
        updateModePermissions();
        emit v2PreviewFinished(false);
        return;
    }
    ++m_v2InteractionEpoch;
    const QJsonArray candidate = BlueprintV2History::appendEdits(
        m_v2Edits, edits, m_v2Baseline.value(QStringLiteral("editTargets")).toObject());
    m_v2PendingPreview = {V2PreviewSource::Topology, candidate};
    m_v2Operation = QStringLiteral("preview");
    updateModePermissions();
    m_v2Reader->preview(m_v2BaselineSourceText, candidate, m_v2Registry);
}
bool MainWindow::isOfflineContext(const QString &workspace) const
{
    return m_offlineProject || EditorExample::isOfflineDirectory(workspace);
}

bool MainWindow::isV2GenerationAvailable() const {
    return canUseV2BuildExport() && !isOfflineContext(m_workspacePathEdit->text());
}
bool MainWindow::canUseV2BuildExport() const {
    return m_v2Mode
        && m_v2CompileState == V2CompileState::Compiled
        && m_v2CompileContext.has_value()
        && m_v2CompileContext->projectEpoch == m_projectEpoch
        && m_v2CompileContext->documentEpoch == m_v2DocumentEpoch
        && m_v2CompileContext->semanticEpoch == m_v2SemanticEpoch
        && m_v2CompileContext->directory == m_v2Directory
        && m_v2CompileContext->sourceText == m_v2BaselineSourceText
        && m_v2CompileContext->sourceSha256 == m_v2BaselineSha256
        && m_v2CompileContext->documentSha256 == m_v2BaselineSha256
        && m_v2CompileContext->registry == m_v2Registry
        && !isV2SemanticModified()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty();
}
void MainWindow::recompileV2Project() {
    if (!m_v2Mode || isV2SemanticModified() || m_v2Uncertain || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return;
    }
    startV2Compile();
}
QString MainWindow::compileHint() const
{
    if (m_v2CompileErrorCode.isEmpty() || m_v2CompileErrorCode == "SOURCE_CHANGED")
        return m_v2CompileError;
    const auto hint = projectHint(m_v2CompileErrorCode);
    return m_v2CompileErrorCode == "PLUGIN_UNTRUSTED"
        ? libraryReadOnlyHint(m_v2Baseline, m_v2Registry, hint) : hint;
}

void MainWindow::showCheckStatus(const QString &message, bool guidance)
{
    // A disk conflict still matters after editing the in-memory blueprint.
    m_v2CheckMessage = m_v2CompileErrorCode == QLatin1String("SOURCE_CHANGED") ? QString() : message;
    m_v2CheckGuidance = guidance;
    statusBar()->showMessage(message);
    if (!guidance) m_v2View->setOperationStatus(message);
}

void MainWindow::startV2Compile(V2CompileTrigger trigger, std::function<void()> prepareExample) {
    if (!m_v2Mode || isV2SemanticModified() || m_v2Uncertain || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return;
    }
    cancelV2Compile();
    m_v2CompileContext.reset();
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    m_v2View->setFailureDetail({});

    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(m_v2Directory, m_v2BaselineSourceText, m_v2BaselineSha256, &diskError)) {
        m_v2CompileState = V2CompileState::Failed;
        m_v2CompileErrorCode = QStringLiteral("SOURCE_CHANGED");
        m_v2CompileError = diskError;
        updateModePermissions();
        showCheckStatus(tr("Check failed: %1").arg(diskError.left(240)));
        const quint64 serial = m_v2CompileSerial;
        const quint64 epoch = m_projectEpoch;
        QTimer::singleShot(0, this, [this, serial, epoch] {
            if (m_v2Mode && m_projectEpoch == epoch && m_v2CompileSerial == serial)
                emit v2CompileFinished(false);
        });
        return;
    }

    PendingV2Compile pending;
    pending.prepareExample = std::move(prepareExample);
    pending.trigger = trigger;
    if (trigger == V2CompileTrigger::UserCheck) showCheckStatus(tr("Checking generation capability…"));
    pending.compileSerial = ++m_v2CompileSerial;
    pending.projectEpoch = m_projectEpoch;
    pending.documentEpoch = m_v2DocumentEpoch;
    pending.semanticEpoch = m_v2SemanticEpoch;
    pending.directory = m_v2Directory;
    pending.canonicalDirectory = m_v2CanonicalDirectory;
    pending.sourceText = m_v2BaselineSourceText;
    pending.expectedSha256 = m_v2BaselineSha256;
    pending.registry = m_v2Registry;
    m_v2PendingCompile = pending;
    m_v2CompileState = V2CompileState::Compiling;
    updateModePermissions();
    m_v2Compiler->compile(pending.sourceText, pending.expectedSha256, pending.registry);
}
void MainWindow::finishV2Compile(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome) {
    const auto pending = std::move(m_v2PendingCompile);
    m_v2PendingCompile.reset();
    if (!pending)
        return;
    if (!m_v2Mode
        || pending->compileSerial != m_v2CompileSerial
        || pending->projectEpoch != m_projectEpoch
        || pending->documentEpoch != m_v2DocumentEpoch
        || pending->semanticEpoch != m_v2SemanticEpoch
        || pending->directory != m_v2Directory
        || pending->sourceText != m_v2BaselineSourceText
        || pending->expectedSha256 != m_v2BaselineSha256
        || pending->registry != m_v2Registry
        || isV2SemanticModified()
        || m_v2Uncertain) {
        return;
    }

    const auto failCompile = [this, restoring = pending->trigger == V2CompileTrigger::LoadOrRestore](const QString &code, const QString &detail) {
        m_v2CompileContext.reset();
        m_v2ActiveGeneration.reset();
        m_v2ReviewContext.reset();
        clearV2BlueprintWatcher();
        if (m_reviewDialog) {
            m_reviewDialog->invalidateContext();
        }
        if (m_generationController->state() == GenerationController::State::Generating
            || m_generationController->state() == GenerationController::State::Success) {
            m_generationController->invalidateContext(BlueprintDocument{}, QString());
        }
        m_v2CompileState = V2CompileState::Failed;
        m_v2CompileErrorCode = code;
        m_v2CompileError = detail;
        m_v2View->setFailureDetail(detail);
        updateModePermissions();
        // An empty canvas is expected while starting a project. Keep the
        // failed check for generation gating and report it on an explicit F5.
        const auto nodes = m_v2Accepted.value("readResult").toObject().value("nodes");
        const bool emptyDraft = restoring && code.contains("NODE_COUNT")
            && nodes.isArray() && nodes.toArray().isEmpty() && m_v2Baseline["writable"].toBool();
        const auto hint = code.isEmpty() ? projectHint({}) : compileHint();
        showCheckStatus(emptyDraft ? hint : tr("Check failed: %1").arg(hint), emptyDraft);
        emit v2CompileFinished(false);
    };

    if (!error.isEmpty() || outcome != BlueprintV2TransportOutcome::Reply) {
        failCompile(QStringLiteral("COMPILE_TRANSPORT_FAILED"), error);
        return;
    }
    const auto result = reply.value(QStringLiteral("result")).toObject();
    if (reply.value(QStringLiteral("canGenerate")) != true
        || result.value(QStringLiteral("status")).toString() != QLatin1String("compiled")) {
        const auto diagnostics = result.value(QStringLiteral("diagnostics")).toArray();
        m_v2CompileDiagnostic = diagnostics.isEmpty() ? QJsonObject{} : diagnostics.first().toObject();
        failCompile(checkFailureCode(result), v2FailureDetail(reply, error, true));
        return;
    }

    QString parseError;
    auto plan = BlueprintV2Runtime::parseCompileReply(reply, pending->expectedSha256, &parseError);
    if (!plan || plan->documentSha256 != pending->expectedSha256) {
        failCompile(QStringLiteral("COMPILE_BRIDGE_REJECTED"),
                    parseError.isEmpty()
                        ? tr("Compile response did not match the expected Blueprint snapshot.")
                        : parseError);
        return;
    }

    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(pending->directory, pending->sourceText, pending->expectedSha256, &diskError)) {
        failCompile(QStringLiteral("SOURCE_CHANGED"), diskError);
        return;
    }

    V2CompileContext context;
    context.projectEpoch = pending->projectEpoch;
    context.documentEpoch = pending->documentEpoch;
    context.semanticEpoch = pending->semanticEpoch;
    context.directory = pending->directory;
    context.canonicalDirectory = pending->canonicalDirectory;
    context.sourceText = pending->sourceText;
    context.sourceSha256 = pending->expectedSha256;
    context.registry = pending->registry;
    context.targetIR = result.value(QStringLiteral("targetIR")).toObject();
    context.document = std::move(plan->document);
    context.documentSha256 = std::move(plan->documentSha256);
    context.coreIrSha256 = std::move(plan->coreIrSha256);
    context.unitIrSha256 = std::move(plan->unitIrSha256);
    m_v2CompileContext = std::move(context);
    // Restore only after compilation has supplied the exact native snapshot.
    // Do not replace an explicit folder selection made while checking.
    if (pending->trigger == V2CompileTrigger::LoadOrRestore && !m_offlineProject
        && m_workspacePathEdit->text() == m_initialWorkspace && !m_initialWorkspace.isNull()) {
        bool verified = false;
        const auto target = expectedProjectWorkspace(&verified);
        if (verified && target != m_initialWorkspace) {
            m_workspacePathEdit->setText(target);
            applyWorkspacePathEdit();
        }
    }
    m_initialWorkspace = {};
    m_v2CompileState = V2CompileState::Compiled;
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    updateModePermissions();
    if (pending->trigger == V2CompileTrigger::UserCheck) showCheckStatus(tr("Check passed. The blueprint is ready for generation."));
    if (pending->prepareExample) pending->prepareExample();
    emit v2CompileFinished(true);
}
void MainWindow::setV2ReaderConfiguration(const QString &node, const QString &entry, int timeout) {
    if (isV2WriteInFlight() || m_v2Operation == QLatin1String("preview")) return;
    cancelV2Load();
    cancelV2Catalog();
    cancelV2Compile();
    if (m_v2Mode) {
        invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
    }
    m_v2NodeExecutable = node;
    m_v2ReaderEntry = entry;
    m_v2TimeoutMs = timeout;
    m_v2Reader->setConfiguration(node, entry, timeout);
    if (m_v2Compiler) m_v2Compiler->setConfiguration(node, entry, timeout);
    if (m_v2CatalogReader) m_v2CatalogReader->setConfiguration(node, entry, timeout);
}
void MainWindow::finishV2Operation(const QJsonObject &reply, const QString &error, BlueprintV2TransportOutcome outcome) {
    const auto operation = m_v2Operation;
    m_v2Operation.clear();
    // Only this load's initial compile can prepare reviews. A failed load drops the callback.
    PendingExample example;
    if (operation == QLatin1String("load")) std::swap(example, m_pendingExample);
    // Verify before any transition prompt can discard the current draft.
    if ((operation == "load" || operation == "create") && error.isEmpty()
        && reply["result"].toObject()["status"] == "loaded"
        && reply["result"].toObject()["sha256"].toString()
            != WorkspaceIo::sha256(reply["readResult"].toObject()["sourceText"].toString().toUtf8())) {
        m_pendingV2Directory.clear();
        m_finishCreateTransition = {};
        m_pendingV2StrictLibrary = false;
        m_pendingV2ReadOnlyFallback = false;
        statusBar()->showMessage(tr("Loaded Blueprint hash does not match source text."));
        updateModePermissions();
        if (operation == "create") emit v2CreateFinished(false);
        else emit v2LoadFinished(false);
        return;
    }
    if (operation == QLatin1String("load")) {
        statusBar()->clearMessage();
        updateModePermissions();
        if (m_pendingV2Directory.isEmpty()) {
            m_pendingV2StrictLibrary = false;
            m_pendingV2ReadOnlyFallback = false;
            return;
        }
        const auto directory = m_pendingV2Directory;
        const auto registry = m_pendingV2Registry;
        const bool strictLibrary = m_pendingV2StrictLibrary;
        const bool readOnlyFallback = m_pendingV2ReadOnlyFallback;
        m_pendingV2Directory.clear();
        if (!error.isEmpty() || reply["readResult"].toObject()["status"] != "read") {
            m_pendingV2StrictLibrary = false;
            m_pendingV2ReadOnlyFallback = false;
            statusBar()->showMessage(tr("Cannot open project: %1").arg(v2FailureDetail(reply,error)));
            emit v2LoadFinished(false);
            return;
        }
        if (m_buildService->isRunning()) {
            m_pendingV2StrictLibrary = false;
            m_pendingV2ReadOnlyFallback = false;
            emit v2LoadFinished(false);
            return;
        }
        const auto reloadTarget = [this, directory, registry, strictLibrary, readOnlyFallback, example] {
            // A save continuation reloads the same target, including its one-time seed.
            m_pendingExample = example;
            m_pendingV2Directory = directory;
            m_pendingV2Registry = registry;
            m_pendingV2StrictLibrary = strictLibrary;
            m_pendingV2ReadOnlyFallback = readOnlyFallback;
            m_v2Operation = QStringLiteral("load");
            updateModePermissions();
            statusBar()->showMessage(tr("Opening project…"));
            m_v2Reader->load(directory,registry);
        };
        const bool confirmedExample = example.prepareReviews && m_exampleConfirmedInteraction == m_v2InteractionEpoch;
        if (m_v2Mode && !confirmedExample && !confirmV2Transition(reloadTarget)) {
            m_pendingV2StrictLibrary = false;
            m_pendingV2ReadOnlyFallback = false;
            emit v2LoadFinished(false);
            return;
        }
        if (example.discardSource) example.discardSource();
        acceptV2Load(reply, directory, registry, false, std::move(example.prepareReviews));
        return;
    }
    if (operation == QLatin1String("create")) {
        const auto directory = m_pendingV2Directory;
        const auto registry = m_pendingV2Registry;
        m_pendingV2Directory.clear();
        const auto result = reply.value(QStringLiteral("result")).toObject();
        const bool success = !directory.isEmpty()
            && error.isEmpty()
            && outcome == BlueprintV2TransportOutcome::Reply
            && result.value(QStringLiteral("status")).toString() != QLatin1String("failed")
            && reply.value(QStringLiteral("readResult")).toObject().value(QStringLiteral("status")).toString() == QLatin1String("read")
            && reply.value(QStringLiteral("writable")).toBool()
            && !m_buildService->isRunning();
        const auto finishTransition = std::move(m_finishCreateTransition);
        if (success && m_newPaths) {
            // Confirm ownership and the exact blank baseline before releasing
            // the current document or committing a new recent project.
            if (m_newPaths->blueprint() != directory || !m_newPaths->isCurrent()
                || (m_homeDraft && !m_homeDraft->matchesProject(directory, reply, registry))) {
                statusBar()->showMessage(tr("The project changed. Request a new preview."));
                updateModePermissions();
                emit v2CreateFinished(false);
                return;
            }
            m_newPaths->commit();
        }
        if (success && (!finishTransition || !finishTransition())) {
            statusBar()->showMessage(tr("Project created, but the current draft changed. Open the new project separately."));
            updateModePermissions();
            emit v2CreateFinished(false);
            return;
        }
        if (!success) {
            const QString msg = tr("Cannot create project: %1").arg(v2FailureDetail(reply, error));
            statusBar()->showMessage(msg);
            if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(msg);
            updateModePermissions();
            emit v2CreateFinished(false);
            return;
        }
        const QPointer<MainWindow> guard(this);
        m_outputProjectKey.clear();
        acceptV2Load(reply, directory, registry, /*alreadyConfirmed=*/true);
        if (guard) emit v2CreateFinished(true);
        return;
    }
    if (operation == QLatin1String("preview")) {
        const PendingV2Preview pending = std::move(m_v2PendingPreview);
        m_v2PendingPreview = {};
        const bool prepared = error.isEmpty() && reply["result"].toObject()["status"] == "prepared";
        const bool success = prepared && (!pending.verify || pending.verify(reply));
        if (success) {
            pushV2SemanticHistory(reply, pending.candidateEdits);
            m_v2Accepted = reply;
            m_v2Edits = pending.candidateEdits;
            m_v2EditorError.clear();
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                m_v2View->setReply(reply["readResult"].toObject());
                if (pending.source == V2PreviewSource::Topology) {
                    m_v2View->setOperationStatus({});
                }
            }
            updateProjectTitle();
            if (pending.source == V2PreviewSource::EditDialog && m_v2Dialog) m_v2Dialog->accept();
        } else {
            const QString detail = prepared ? tr("The project changed. Request a new preview.")
                                            : v2FailureDetail(reply, error);
            if (m_v2View) m_v2View->setFailureDetail(prepared ? detail : v2FailureDetail(reply, error, true));
            if (pending.source == V2PreviewSource::EditDialog && m_v2Dialog) {
                m_v2Dialog->showError(tr("Preview rejected.\n%1").arg(detail));
            } else {
                m_v2EditorError = prepared ? detail : tr("Topology edit rejected.\n%1").arg(detail);
                statusBar()->showMessage(m_v2EditorError);
                if (m_v2View) m_v2View->setOperationStatus({}); // setEditorState displays the rejection.
            }
        }
        updateModePermissions();
        emit v2PreviewFinished(success);
        return;
    }
    if (operation == QLatin1String("save-as")) {
        const QString targetDir = m_pendingV2SaveAsDirectory;
        const QString expectedSource = m_pendingV2SaveAsSourceText;
        const QString expectedSha = m_pendingV2SaveAsExpectedSha256;
        const auto originalLayout = std::exchange(m_pendingV2SaveAsLayout, {});
        m_pendingV2SaveAsDirectory.clear();
        m_pendingV2SaveAsSourceText.clear();
        m_pendingV2SaveAsExpectedSha256.clear();
        const auto result = reply.value(QStringLiteral("result")).toObject();
        const QString returnedSource = reply.value(QStringLiteral("readResult")).toObject()
                                           .value(QStringLiteral("sourceText")).toString();
        const QString returnedSourceSha = WorkspaceIo::sha256(returnedSource.toUtf8());
        const QString returnedResultSha = result.value(QStringLiteral("sha256")).toString();
        const bool transportOk = !targetDir.isEmpty()
            && error.isEmpty()
            && outcome == BlueprintV2TransportOutcome::Reply
            && result.value(QStringLiteral("status")).toString() != QLatin1String("failed")
            && reply.value(QStringLiteral("readResult")).toObject().value(QStringLiteral("status")).toString() == QLatin1String("read")
            && reply.value(QStringLiteral("writable")).toBool();
        const bool payloadMatches = !expectedSource.isEmpty()
            && returnedSource == expectedSource
            && returnedSourceSha == expectedSha
            && returnedResultSha == expectedSha;
        const bool success = transportOk && payloadMatches;
        if (success) {
            // The scene rebuild cancels any unfinished drag. Copy the same
            // committed positions, keeping moves released during the write.
            m_v2View->cancelActiveDrag();
            const auto capturedLayout = m_v2LayoutDirty ? m_v2View->exportLayout() : originalLayout;
            resetProjectGenerationContext();
            cancelV2Catalog();
            ++m_v2InteractionEpoch;
            ++m_v2DocumentEpoch;
            ++m_v2SemanticEpoch;
            clearV2Resume();
            m_v2Directory = targetDir;
            m_v2CanonicalDirectory = resolveCanonicalPath(targetDir);
            m_v2Baseline = reply;
            m_v2Baseline["writable"] = true;
            m_v2Accepted = m_v2Baseline;
            m_v2Edits = {};
            m_v2Uncertain = false;
            m_v2EditorError.clear();
            m_v2BaselineSourceText = returnedSource;
            m_v2BaselineSha256 = returnedSourceSha;
            m_v2History.reset(m_v2Baseline);
            m_v2UndoTimeline.removeAll(V2UndoKind::Semantic);
            m_v2RedoTimeline.removeAll(V2UndoKind::Semantic);
            m_v2CompileContext.reset();
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
            m_v2LastGenerationError.clear();
            m_v2CompileState = V2CompileState::None;
            m_outputProjectKey.clear(); // Save As starts a separate project.
            const auto workspaceWarning = restoreProjectWorkspace();
            BlueprintV2Layout existingLayout;
            bool foundLayout = false;
            QString layoutError;
            const QString blueprintFile = QDir(targetDir).filePath(QStringLiteral("blueprint.json"));
            const bool layoutOpened = m_v2LayoutStore->open(blueprintFile, existingLayout, foundLayout, layoutError);
            // A clean source layout still needs its own copy at the new identity.
            // Never adopt an existing target layout as our overwrite baseline.
            if (foundLayout)
                layoutError = tr("The destination already has a layout. Its file was not replaced.");
            const bool copied = layoutOpened && !foundLayout
                && m_v2LayoutStore->save(capturedLayout, layoutError);
            m_v2LayoutWritable = copied;
            m_v2LayoutDirty = !copied;
            m_v2LayoutNotice = !layoutOpened ? V2LayoutNotice::OpenFailed
                : copied ? V2LayoutNotice::None : V2LayoutNotice::SaveFailed;
            m_v2LayoutErrorDetail = layoutError;
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                if (m_v2View) {
                    m_v2View->setLayoutModified(!copied);
                    m_v2View->setReply(reply["readResult"].toObject());
                }
            }
            statusBar()->showMessage(copied ? tr("Blueprint saved to new directory.")
                : tr("Blueprint saved, but its layout was not copied. %1").arg(layoutError));
            if (m_v2View) m_v2View->setOperationStatus(workspaceWarning.isEmpty()
                ? statusBar()->currentMessage() : workspaceWarning);
            updateModePermissions();
            updateProjectTitle();
            const quint64 savedEpoch = m_projectEpoch;
            const quint64 savedDocumentEpoch = m_v2DocumentEpoch;
            const quint64 savedSemanticEpoch = m_v2SemanticEpoch;
            const QString savedDirectory = m_v2Directory;
            const QPointer<MainWindow> guard(this);
            emit v2SaveAsFinished(true);
            if (!guard) return;
            emit v2SaveFinished(true);
            if (!guard) return;
            if (m_v2Mode && savedEpoch == m_projectEpoch && savedDocumentEpoch == m_v2DocumentEpoch
                && savedSemanticEpoch == m_v2SemanticEpoch && savedDirectory == m_v2Directory
                && m_v2Operation.isEmpty() && !m_v2Dialog && !isV2SemanticModified() && !m_v2Uncertain) {
                startV2Catalog();
                if (m_v2CompileState == V2CompileState::None) {
                    startV2Compile();
                }
            }
            return;
        }
        const QString message = (transportOk && !payloadMatches)
            ? tr("Blueprint Save As verification failed: saved bytes or SHA-256 did not match accepted draft; original project retained.")
            : outcome == BlueprintV2TransportOutcome::Unknown
                ? tr("Blueprint Save As outcome unknown for the target directory; original project retained.")
                : tr("Blueprint Save As failed; original project retained.");
        const QString detail = v2FailureDetail(reply, error);
        statusBar()->showMessage(detail.isEmpty() ? message : (message + "\n" + detail));
        if (m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
        updateModePermissions();
        updateProjectTitle();
        const QPointer<MainWindow> guard(this);
        emit v2SaveAsFinished(false);
        if (guard) emit v2SaveFinished(false);
        return;
    }
    if (operation == QLatin1String("save")) {
        const QString expectedSource = m_pendingV2SaveSourceText;
        const QString expectedSha = m_pendingV2SaveExpectedSha256;
        m_pendingV2SaveSourceText.clear();
        m_pendingV2SaveExpectedSha256.clear();
        const auto result = reply["result"].toObject();
        const QString returnedSource = reply.value(QStringLiteral("readResult")).toObject()
                                           .value(QStringLiteral("sourceText")).toString();
        const QString returnedSourceSha = WorkspaceIo::sha256(returnedSource.toUtf8());
        const QString returnedResultSha = result.value(QStringLiteral("sha256")).toString();
        const bool transportVerified = error.isEmpty()
            && outcome == BlueprintV2TransportOutcome::Reply
            && result["status"] == "saved"
            && result["writeState"] == "verified";
        const bool payloadMatches = !expectedSource.isEmpty()
            && returnedSource == expectedSource
            && returnedSourceSha == expectedSha
            && returnedResultSha == expectedSha;
        const bool success = transportVerified && payloadMatches;
        const auto epoch = m_v2ResumeEpoch;
        const auto serial = m_v2ResumeSerial;
        const auto interaction = m_v2ResumeInteractionEpoch;
        const auto directory = m_v2ResumeDirectory;
        const auto *pendingCreate = m_newPaths.get();
        auto resume = std::move(m_v2Resume);
        clearV2Resume();
        if (success) {
            QString savedMessage = tr("Blueprint saved and verified.");
            if (m_v2LayoutWritable && m_v2LayoutStore->hasRetainedPositions()
                && !m_v2LayoutStore->commitDeletions(deletedLayoutNodes(m_v2Baseline, reply), m_v2LayoutErrorDetail)) {
                // The blueprint is verified, but a competing layout writer
                // must not be overwritten or silently dismissed on close.
                m_v2LayoutWritable = false;
                m_v2LayoutDirty = true;
                // Undoing a later move cannot resolve this disk conflict.
                m_v2View->setLayoutModified(true);
                m_v2LayoutNotice = V2LayoutNotice::SaveFailed;
                savedMessage += QLatin1Char(' ') + tr("Blueprint layout save failed: %1").arg(m_v2LayoutErrorDetail);
            }
            m_v2Baseline = reply;
            m_v2Baseline["writable"] = true;
            m_v2Accepted = m_v2Baseline;
            m_v2Edits = {};
            m_v2Uncertain = false;
            m_v2EditorError.clear();
            m_v2BaselineSourceText = returnedSource;
            m_v2BaselineSha256 = returnedSourceSha;
            m_v2History.reset(m_v2Baseline);
            m_v2UndoTimeline.removeAll(V2UndoKind::Semantic);
            m_v2RedoTimeline.removeAll(V2UndoKind::Semantic);
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                m_v2View->setReply(reply["readResult"].toObject());
            }
            statusBar()->showMessage(savedMessage);
        } else {
            const bool digestMismatch = transportVerified && !payloadMatches;
            m_v2Uncertain = outcome == BlueprintV2TransportOutcome::Unknown
                || result["writeState"] == "committed-unverified"
                || digestMismatch;
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            const auto message = digestMismatch
                ? tr("Save outcome unknown: saved bytes or SHA-256 did not match accepted draft. Inspect the file and explicitly reload before saving again.")
                : m_v2Uncertain
                    ? tr("Save outcome unknown. Inspect the file and explicitly reload before saving again.")
                    : outcome == BlueprintV2TransportOutcome::NotDispatched
                        ? tr("Blueprint was not written; draft retained and saving can be retried.")
                        : tr("Blueprint save failed; draft retained.");
            const QString detail = v2FailureDetail(reply, error);
            statusBar()->showMessage(detail.isEmpty() ? message : (message + "\n" + detail));
        }
        m_v2View->setOperationStatus(statusBar()->currentMessage());
        updateModePermissions();
        updateProjectTitle();
        const quint64 savedEpoch = m_projectEpoch;
        const quint64 savedDocumentEpoch = m_v2DocumentEpoch;
        const quint64 savedSemanticEpoch = m_v2SemanticEpoch;
        const QString savedDirectory = m_v2Directory;
        const QPointer<MainWindow> guard(this);
        emit v2SaveFinished(success);
        if (!guard) return;
        // Completion listeners or in-flight user edits can start a newer interaction or dirty the layout.
        // Resume only while the same clean v2 document and the original intent still own the UI.
        if (success && resume && m_v2Mode && epoch == m_projectEpoch && serial == m_v2LoadSerial &&
            interaction == m_v2InteractionEpoch && directory == m_v2Directory &&
            m_v2Operation.isEmpty() && !m_v2Dialog && !isModified() && !m_v2Uncertain) {
            resume();
        } else if (resume && pendingCreate && m_newPaths.get() == pendingCreate) {
            // Release only empty, identity-matched directories before notifying observers.
            m_newPaths.reset();
            emit v2CreateFinished(false);
        } else if (success && m_v2Mode && savedEpoch == m_projectEpoch && savedDocumentEpoch == m_v2DocumentEpoch &&
                   savedSemanticEpoch == m_v2SemanticEpoch && savedDirectory == m_v2Directory &&
                   m_v2Operation.isEmpty() && !m_v2Dialog && !isV2SemanticModified() && !m_v2Uncertain &&
                   m_v2CompileState == V2CompileState::None) {
            startV2Compile();
        }
    }
}
void MainWindow::acceptV2Load(const QJsonObject &reply,const QString &directory,const QJsonObject &registry,
                              bool alreadyConfirmed, std::function<void()> prepareExample) {
    const auto serial=m_v2LoadSerial;
    if(!alreadyConfirmed){
        if(!m_workspaceBrowser->requestCanDiscardChanges()||serial!=m_v2LoadSerial){emit v2LoadFinished(false);return;}
    }
    resetProjectGenerationContext();
    cancelV2Catalog();
    ++m_v2InteractionEpoch;
    ++m_v2DocumentEpoch;
    ++m_v2SemanticEpoch;
    clearV2Resume();
    // Fit the initial graph or restore the saved viewport without a later
    // asynchronous check opening the build log on top of it.
    m_buildDock->hide();
    m_v2Mode=true;m_v2Directory=directory;m_v2CanonicalDirectory=resolveCanonicalPath(directory);m_v2Registry=registry;m_v2Baseline=reply;m_v2Accepted=reply;m_v2Edits={};m_v2Uncertain=false;
    m_showOutputOnReturn = m_showWorkspaceOnReturn = false;
    setWorkbenchHome(false);
    layout()->activate();
    const bool strictLibrary = m_pendingV2StrictLibrary;
    const bool readOnlyFallback = m_pendingV2ReadOnlyFallback;
    m_pendingV2StrictLibrary = false;
    m_pendingV2ReadOnlyFallback = false;
    const auto registryLocks = registry.value(QStringLiteral("trustedLocks")).toArray();
    const bool libraryVerified = loadedContentMatchesRegistry(reply, registry);
    if (readOnlyFallback || (!libraryVerified && (strictLibrary || !registryLocks.isEmpty()))) {
        // Keep the loaded document and unknown data intact, but never allow writes.
        m_v2Baseline[QStringLiteral("writable")] = false;
        m_v2Baseline[QStringLiteral("libraryMismatch")] = true;
    }
    m_v2EditorError.clear();
    m_v2CatalogNodes = {};
    m_v2History.reset(reply);
    m_v2UndoTimeline.clear();
    m_v2RedoTimeline.clear();
    m_v2BaselineSourceText = reply["readResult"].toObject()["sourceText"].toString();
    m_v2BaselineSha256 = WorkspaceIo::sha256(m_v2BaselineSourceText.toUtf8());
    m_v2CompileContext.reset();
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    m_v2CompileState = V2CompileState::None;
    const auto workspaceWarning = restoreProjectWorkspace(bool(prepareExample));
    BlueprintV2Layout loadedLayout;
    bool layoutFound = false;
    QString layoutError;
    const QString blueprintFile = QDir(directory).filePath(QStringLiteral("blueprint.json"));
    const bool layoutOpened = m_v2LayoutStore->open(blueprintFile, loadedLayout, layoutFound, layoutError);
    m_v2LayoutWritable = layoutOpened;
    m_v2LayoutDirty = false;
    if (!layoutOpened) {
        m_v2LayoutNotice = V2LayoutNotice::OpenFailed;
        m_v2LayoutErrorDetail = layoutError;
    } else {
        m_v2LayoutNotice = V2LayoutNotice::None;
        m_v2LayoutErrorDetail.clear();
    }

    {
        const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
        m_v2View->setOperationStatus({});
        m_v2View->setGenerationCapability(false);
        m_v2View->setEditorCatalog({}, singleV2UnitId(reply["readResult"].toObject()));
        updateModePermissions();
        if (m_v2View->isVisible() && m_v2View->layout()) {
            m_v2View->layout()->activate();
        }
        m_v2View->openDocument(reply["readResult"].toObject(),
                               (layoutOpened && layoutFound) ? &loadedLayout : nullptr);
    }
    const QString libraryNotice = m_v2Baseline.value(QStringLiteral("libraryMismatch")).toBool()
        ? libraryReadOnlyHint(m_v2Baseline, registry,
              tr("Node library does not match this project. The project opened read-only; use Relocate node library to choose the matching trusted declaration file."))
        : QString();
    if (!workspaceWarning.isEmpty()) {
        m_v2View->setOperationStatus(libraryNotice.isEmpty()
            ? workspaceWarning : workspaceWarning + QLatin1Char('\n') + libraryNotice);
    } else if (!libraryNotice.isEmpty()) {
        m_v2View->setOperationStatus(libraryNotice);
    } else if (!m_exampleWorkspace.isEmpty()) {
        // Restored reviews need the identity from this load's successful compile.
        connect(this, &MainWindow::v2CompileFinished, this, [this, epoch = m_v2DocumentEpoch](bool ok) {
            if (ok && epoch == m_v2DocumentEpoch) showExampleReviewProgress();
        }, Qt::SingleShotConnection);
    }
    updateProjectTitle();
    if (!layoutOpened) {
        statusBar()->showMessage(
            tr("Layout could not be loaded; layout saving is disabled until explicit reopen: %1")
                .arg(layoutError));
    }
    const quint64 loadedEpoch = m_projectEpoch;
    const quint64 loadedDocumentEpoch = m_v2DocumentEpoch;
    const quint64 loadedSemanticEpoch = m_v2SemanticEpoch;
    const QPointer<MainWindow> guard(this);
    emit v2LoadFinished(true);
    if (guard && m_v2Mode && loadedEpoch == m_projectEpoch && loadedDocumentEpoch == m_v2DocumentEpoch
        && loadedSemanticEpoch == m_v2SemanticEpoch && !isV2SemanticModified() && !m_v2Uncertain
        && m_v2Operation.isEmpty() && !m_v2Dialog) {
        startV2Catalog();
        // A confirmed home draft immediately replaces this empty baseline.
        // Its saved graph will be compiled by the regular save/check flow.
        const bool replay = m_homeDraft && m_newPaths && m_newPaths->blueprint() == directory;
        if (!replay && m_v2CompileState == V2CompileState::None) {
            startV2Compile(V2CompileTrigger::LoadOrRestore, std::move(prepareExample));
        }
    }
}

void MainWindow::clearV2Resume()
{
    m_v2Resume = {};
    m_v2ResumeEpoch = 0;
    m_v2ResumeSerial = 0;
    m_v2ResumeInteractionEpoch = 0;
    m_v2ResumeDirectory.clear();
}

bool MainWindow::saveV2Layout()
{
    return saveV2LayoutInternal(/*bumpInteractionEpoch=*/true);
}

bool MainWindow::saveV2LayoutInternal(bool bumpInteractionEpoch)
{
    if (!m_v2Mode || !m_v2LayoutWritable || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return false;
    }
    if (bumpInteractionEpoch) {
        ++m_v2InteractionEpoch;
    }
    const BlueprintV2Layout layout = m_v2View->exportLayout();
    QString error;
    const auto pendingDeletions = isV2SemanticModified()
        ? deletedLayoutNodes(m_v2Baseline, m_v2Accepted) : QSet<QString>{};
    if (!m_v2LayoutStore->save(layout, error, pendingDeletions,
                               m_v2View->movedBeforeDeletion(pendingDeletions))) {
        m_v2LayoutWritable = false;
        m_v2LayoutDirty = true;
        m_v2LayoutNotice = V2LayoutNotice::SaveFailed;
        m_v2LayoutErrorDetail = error;
        updateV2LayoutUi();
        updateProjectTitle();
        statusBar()->showMessage(tr("Blueprint layout save failed: %1").arg(error));
        emit v2LayoutSaveFinished(false);
        return false;
    }
    m_v2LayoutDirty = false;
    if (m_v2View) {
        m_v2View->setLayoutModified(false);
    }
    // Success is shown in the status bar. Inserting a notice above the canvas
    // here would shrink the viewport immediately after saving its fit.
    m_v2LayoutNotice = V2LayoutNotice::None;
    m_v2LayoutErrorDetail.clear();
    updateV2LayoutUi();
    updateProjectTitle();
    updateModePermissions();
    statusBar()->showMessage(tr("Blueprint layout saved."));
    emit v2LayoutSaveFinished(true);
    return true;
}

void MainWindow::updateV2LayoutUi()
{
    const bool busy = !m_v2Operation.isEmpty();
    const bool canSaveLayout = m_v2Mode && m_v2LayoutWritable && !busy;
    if (m_saveV2LayoutAction) {
        m_saveV2LayoutAction->setEnabled(canSaveLayout);
    }
    if (!m_v2View) {
        return;
    }
    QString notice;
    if (m_v2Mode) {
        switch (m_v2LayoutNotice) {
        case V2LayoutNotice::None:
            break;
        case V2LayoutNotice::OpenFailed:
            notice = tr("Layout could not be loaded; layout saving is disabled until explicit reopen: %1")
                         .arg(m_v2LayoutErrorDetail);
            break;
        case V2LayoutNotice::SaveFailed:
            notice = tr("Blueprint layout save failed: %1").arg(m_v2LayoutErrorDetail);
            break;
        }
    }
    m_v2View->setLayoutSaveState(canSaveLayout, isV2LayoutModified(), notice);
}
void MainWindow::suggestBlueprintEdits(const QString &initialPrompt, bool useAi)
{
    if (!m_suggestBlueprintAction->isEnabled())
        return;
    const QPointer<MainWindow> owner(this);
    const bool fromChat = !initialPrompt.isEmpty();
    const auto revision = m_chat->promptRevision();
    const auto current = [owner, fromChat, revision, project = m_projectEpoch, document = m_v2DocumentEpoch,
                          semantic = m_v2SemanticEpoch, source = v2AcceptedSourceText()] {
        return owner && owner->m_suggestBlueprintAction->isEnabled()
            && (!fromChat || revision == owner->m_chat->promptRevision())
            && owner->m_projectEpoch == project && owner->m_v2DocumentEpoch == document
            && owner->m_v2SemanticEpoch == semantic && owner->v2AcceptedSourceText() == source
            && verifyV2DiskBlueprintUnchanged(owner->m_v2Directory, owner->m_v2BaselineSourceText,
                                              owner->m_v2BaselineSha256, nullptr);
    };
    if (!current()) {
        statusBar()->showMessage(tr("The blueprint changed on disk. Reload it before requesting suggestions."));
        return;
    }
    const auto online = [owner, current] {
        return current() && !owner->isOfflineContext(owner->m_workspacePathEdit->text());
    };
    BlueprintSuggestionContext context{m_v2NodeExecutable, m_v2ReaderEntry, m_currentLanguage, m_v2TimeoutMs,
                                        m_v2Baseline, m_v2Accepted, m_v2Registry, m_v2Edits, m_v2View->exportLayout(),
                                        m_generationController->clientFactory(), current, online};
    auto *dialog = new BlueprintSuggestionDialog(std::move(context), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    if (fromChat) {
        dialog->startRequest(initialPrompt, useAi);
        connect(dialog, &QDialog::rejected, this, [this, dialog, revision, project = m_projectEpoch] {
            if (project == m_projectEpoch && revision == m_chat->promptRevision())
                m_chat->restorePrompt(dialog->prompt(), dialog->useAi());
        });
    }
    connect(dialog, &QDialog::accepted, this, [this, dialog, current, fromChat] {
        const QJsonObject preview = dialog->verifiedPreview();
        if (!current() || preview.isEmpty()) {
            statusBar()->showMessage(tr("The project changed. Request a new preview."));
            return;
        }
        // Commit the exact preview the user saw as one unsaved history entry.
        // Never dispatch a save or a code generation request from this action.
        ++m_v2InteractionEpoch;
        const auto edits = dialog->editsFromBaseline();
        const bool fromEmpty = m_v2Accepted["readResult"].toObject()["nodes"].toArray().isEmpty();
        pushV2SemanticHistory(preview, edits);
        applyV2HistoryState(preview, edits);
        m_chat->recordSuggestion(dialog->prompt(), dialog->summary(), dialog->useAi(), fromChat);
        if (fromChat && m_workbench->mode() == P2GWorkbench::Mode::Chat)
            m_workbench->setMode(P2GWorkbench::Mode::Split);
        // The empty canvas is centred on the origin. Retaining that viewport
        // would clip the first generated graph. Preserve later user pan/zoom.
        if (fromEmpty) m_v2View->fitView();
        statusBar()->showMessage(edits.isEmpty() ? tr("Blueprint restored to the saved version.")
            : tr("Blueprint updated. Check the canvas and save before generating code."));
        emit v2PreviewFinished(true);
    });
    dialog->open();
}

void MainWindow::editV2Values() {
    if(!m_v2Mode||!m_v2Operation.isEmpty()||m_v2Dialog||m_v2Uncertain||!m_v2Baseline["writable"].toBool())return;
    ++m_v2InteractionEpoch;
    BlueprintV2EditDialog dialog(m_v2Accepted["editTargets"].toObject(),m_v2View->selectedSourceIndex(),m_v2Baseline["editTargets"].toObject(),m_v2Edits,this);
    dialog.setNodeType(m_v2View->selectedNodeType());
    m_v2Dialog=&dialog;
    const auto epoch=m_projectEpoch;
    connect(&dialog,&BlueprintV2EditDialog::previewRequested,this,[this,&dialog,epoch]{
        if(epoch!=m_projectEpoch||!m_v2Operation.isEmpty())return;
        const QJsonArray delta = dialog.deltaEdits();
        const QJsonArray candidate = dialog.edits();
        if (delta.isEmpty()) {
            dialog.accept();
            emit v2PreviewFinished(true);
            return;
        }
        if(candidate.isEmpty()){
            const bool wasSemanticDirty = !m_v2Edits.isEmpty();
            pushV2SemanticHistory(m_v2Baseline, {});
            m_v2Accepted=m_v2Baseline;m_v2Edits={};m_v2EditorError.clear();
            if (wasSemanticDirty) {
                invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            }
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                m_v2View->setReply(m_v2Baseline["readResult"].toObject());
            }
            updateModePermissions();updateProjectTitle();dialog.accept();emit v2PreviewFinished(true);return;
        }
        m_v2PendingPreview = {V2PreviewSource::EditDialog, candidate};
        dialog.setPending(true);m_v2Operation=QStringLiteral("preview");updateModePermissions();m_v2Reader->preview(m_v2BaselineSourceText,candidate,m_v2Registry);
    });
    const QPointer<MainWindow> guard(this);
    dialog.exec();
    if (!guard) return;
    m_v2Dialog=nullptr;
    updateModePermissions();
    if (m_v2Mode && epoch == m_projectEpoch && !isV2SemanticModified() && !m_v2Uncertain
        && m_v2Operation.isEmpty() && m_v2CompileState == V2CompileState::None) {
        startV2Compile();
    }
}
bool MainWindow::confirmV2Transition(std::function<void()> resume) {
    if (!m_v2Operation.isEmpty() || m_v2Dialog) return false;
    if (!isModified()) return true;
    const quint64 epoch = m_projectEpoch;
    const quint64 serial = m_v2LoadSerial;
    const quint64 interaction = m_v2InteractionEpoch;
    const QString directory = m_v2Directory;
    const bool semanticDirty = isV2SemanticModified();
    const bool layoutDirty = isV2LayoutModified();
    const bool canSaveSemantic = !semanticDirty || (m_v2Baseline["writable"].toBool() && !m_v2Uncertain);
    const bool canSaveLayout = !layoutDirty || m_v2LayoutWritable;
    const bool canSaveAll = canSaveSemantic && canSaveLayout;

    QMessageBox prompt(QMessageBox::Warning, tr("Unsaved blueprint changes"),
                       tr("Save changes to the current blueprint project?"),
                       QMessageBox::NoButton, this);
    prompt.setObjectName(QStringLiteral("unsavedBlueprintChangesDialog"));
    auto *save = prompt.addButton(tr("Save"), QMessageBox::AcceptRole);
    save->setObjectName(QStringLiteral("saveBlueprintChangesButton"));
    save->setEnabled(canSaveAll);
    auto *discard = prompt.addButton(tr("Discard"), QMessageBox::DestructiveRole);
    discard->setObjectName(QStringLiteral("discardBlueprintChangesButton"));
    auto *cancel = prompt.addButton(tr("Cancel"), QMessageBox::RejectRole);
    cancel->setObjectName(QStringLiteral("cancelBlueprintChangesButton"));
    prompt.setDefaultButton(cancel);
    prompt.setEscapeButton(cancel);
    prompt.exec();

    if (!m_v2Mode || epoch != m_projectEpoch || serial != m_v2LoadSerial
        || interaction != m_v2InteractionEpoch || directory != m_v2Directory
        || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return false;
    }
    if (prompt.clickedButton() == save) {
        // Save layout synchronously first if dirty; partial success is preserved even if semantic save later fails.
        if (isV2LayoutModified()) {
            if (!saveV2LayoutInternal(/*bumpInteractionEpoch=*/false)) {
                return false;
            }
            if (!m_v2Mode || epoch != m_projectEpoch || serial != m_v2LoadSerial
                || interaction != m_v2InteractionEpoch || directory != m_v2Directory
                || !m_v2Operation.isEmpty() || m_v2Dialog || isV2LayoutModified()) {
                return false;
            }
        }
        if (!isV2SemanticModified()) {
            return !isModified();
        }
        m_v2Resume = std::move(resume);
        m_v2ResumeEpoch = m_projectEpoch;
        m_v2ResumeSerial = m_v2LoadSerial;
        m_v2ResumeInteractionEpoch = m_v2InteractionEpoch;
        m_v2ResumeDirectory = m_v2Directory;
        if (!saveProject()) {
            clearV2Resume();
        }
        return false;
    }
    return prompt.clickedButton() == discard;
}
void MainWindow::createV2Project(const QString &directory,
                                 const QString &projectId,
                                 const QString &projectName,
                                 const QString &targetId,
                                 const QJsonObject &registry) {
    if (isV2WriteInFlight() || m_v2Operation == QLatin1String("preview") || m_v2Dialog) return;
    const auto failed = [this](const QString &error) {
        statusBar()->showMessage(tr("Cannot create project: %1").arg(error));
        if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
        emit v2CreateFinished(false);
    };
    if (m_reviewDialog && !m_reviewDialog->isWindow()) {
        showWorkbenchReview();
        emit v2CreateFinished(false);
        return;
    }
    if (m_runtime->isRunning()) { failed(tr("Close the running application or click Stop first.")); return; }
    if (m_buildService->isRunning()) { failed(tr("Finish the active build before creating Blueprint.")); return; }
    if (isBackgroundBuildBusy()) { failed(tr("Finish the active deployment, export or environment operation before creating Blueprint.")); return; }
    QString pathError;
    if (!WorkspaceFilePolicy::validatePathSpelling(directory, &pathError)) {
        failed(pathError);
        return;
    }
    if (directory.trimmed().isEmpty() || projectId.trimmed().isEmpty()
        || projectName.trimmed().isEmpty() || targetId.trimmed().isEmpty()
        || !registry.contains(QStringLiteral("descriptors"))
        || !registry.contains(QStringLiteral("trustedLocks"))) {
        failed(tr("Directory, project ID, project name, target ID, and trusted registry are required."));
        return;
    }
    if (m_v2Mode && !confirmV2Transition([this, directory, projectId, projectName, targetId, registry] {
            createV2Project(directory, projectId, projectName, targetId, registry);
        })) {
        if (m_v2Operation != QLatin1String("save"))
            emit v2CreateFinished(false);
        return;
    }
    const quint64 origin = m_projectEpoch;
    const quint64 interaction = m_v2InteractionEpoch;
    const auto serial = m_v2LoadSerial;
    std::function<void()> discardSource;
    if (!m_workspaceBrowser->requestCanDiscardChanges(&discardSource) || origin != m_projectEpoch
        || interaction != m_v2InteractionEpoch || serial != m_v2LoadSerial || isV2WriteInFlight()) {
        emit v2CreateFinished(false);
        return;
    }
    // A save or discard prompt can run an event loop after the folders
    // have been created. Do not hand a replacement folder to the reader.
    const auto target = normalizedProjectDirectory(directory);
    if (m_newPaths && (m_newPaths->blueprint() != target || !m_newPaths->isCurrent())) {
        failed(tr("The project changed. Request a new preview."));
        return;
    }
    cancelV2Load();
    m_pendingV2Directory = target;
    m_pendingV2Registry = registry;
    // Keep the source and its undo history until the reader confirms creation.
    // A newer edit is outside the original discard confirmation.
    m_finishCreateTransition = [this, origin, interaction, discardSource = std::move(discardSource)] {
        if (origin != m_projectEpoch || interaction != m_v2InteractionEpoch) return false;
        if (discardSource) discardSource();
        return !m_workspaceBrowser->hasUnsavedChanges();
    };
    m_v2Operation = QStringLiteral("create");
    updateModePermissions();
    statusBar()->showMessage(tr("Creating blueprint project…"));
    if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
    m_v2Reader->createProject(m_pendingV2Directory, projectId, projectName, targetId, registry);
}
void MainWindow::chooseNewV2Project() {
    if (isV2WriteInFlight() || m_v2Operation == QLatin1String("preview") || m_v2Dialog) return;
    if (m_v2Mode) ++m_v2InteractionEpoch;
    BlueprintV2ProjectDialog dialog(this);
    dialog.setConfiguration(m_v2NodeExecutable, m_v2ReaderEntry);
    // Suggest a parent folder that works as it is, so that a project only needs a name.
    dialog.setDirectory(P2GDraft::suggestParentDirectory());
    while (dialog.exec() == QDialog::Accepted) {
        auto paths = std::make_unique<ProjectPaths>();
        QString error;
        if (!paths->create(dialog.directory(), dialog.folderName(), &error)) {
            dialog.showCreationError(error);
            continue;
        }
        const auto directory = paths->blueprint();
        m_newPaths = std::move(paths);
        connect(this, &MainWindow::v2CreateFinished, this, [this] { m_newPaths.reset(); },
                Qt::SingleShotConnection);
        createV2Project(directory, dialog.projectId(), dialog.projectName(), dialog.targetId(), dialog.registry());
        break;
    }
}
QString MainWindow::restoreProjectWorkspace(bool creatingExample)
{
    // Re-check the actual directories after asynchronous loading or setup.
    // Only openOfflineExample may populate a newly created workspace.
    const auto example = EditorExample::pairedPaths(m_v2Directory);
    m_offlineProject = m_offlineProject || example.has_value()
        || EditorExample::isOfflineDirectory(m_v2Directory);
    // A reload after an external edit may replace blueprint.json but must
    // still refer to the same project directory and parent.
    const auto key = m_offlineProject ? QString() : ProjectPaths::directoryKey(m_v2Directory);
    const bool reloading = !key.isEmpty() && key == m_outputProjectKey
        && !EditorExample::isOfflineDirectory(m_workspacePathEdit->text());
    m_outputProjectKey = key;
    // A previous deployment destination can overlap this project's build or
    // export directory. Keep it only when reloading the same project.
    if (!reloading) m_deployTargetEdit->clear();
    const auto root = m_offlineProject ? QString() : ProjectPaths::managedRoot(m_v2Directory);
    if (!m_offlineProject && !reloading) {
        const auto projects = EditorChrome::recentDirectories(root.isEmpty() ? m_v2Directory : root);
        m_workbench->setRecentProjects(projects);
        m_welcome->setRecentProjects(projects);
    }
    const auto workspace = root.isEmpty() ? QString() : QDir(root).filePath("workspace");
    m_workspaceBrowser->setManagedWorkspace(workspace);
    m_initialWorkspace = !m_offlineProject && !reloading ? (workspace.isEmpty() ? QStringLiteral("") : workspace) : QString();
    if (!m_offlineProject) {
        if (!reloading) {
            m_exportTargetEdit->clear();
            m_buildDirectoryEdit->setText(root.isEmpty() ? QString() : QDir(root).filePath("build"));
            m_workspacePathEdit->setText(workspace);
        }
        applyWorkspacePathEdit();
        if (ProjectPaths::conflictsWithBlueprint(m_buildDirectoryEdit->text())) {
            m_buildDirectoryEdit->clear();
            return tr("The build directory contains a blueprint project. Choose a different build directory.");
        }
        return {};
    }

    // Never inherit a different project's build cache or export destination.
    m_exampleWorkspace.clear();
    m_buildDirectoryEdit->clear();
    m_exportTargetEdit->clear();
    const bool hasReview = example
        && QFileInfo(QDir(example->workspace).filePath("generation-manifest.json")).isFile();
    m_workspacePathEdit->setText(hasReview ? example->workspace : QString());
    applyWorkspacePathEdit();
    if (!m_offlineProject) return {};
    if (!hasReview && creatingExample)
        return tr("Preparing the offline review…");
    if (!hasReview || m_workspacePathEdit->text() != example->workspace)
        return tr("The offline review workspace is unavailable. Create a fresh example from the welcome screen.");

    m_exampleWorkspace = example->workspace;
    m_buildDirectoryEdit->setText(example->build);
    m_exportTargetEdit->setText(example->exportDirectory);
    return exampleOutputWarning(*example);
}

void MainWindow::clearExampleReviewProgress()
{
    if (m_exampleProgress.isEmpty()) return;
    // A more recent diagnostic may have replaced the hint in the shared label.
    if (m_v2View->operationStatus() == m_exampleProgress)
        m_v2View->setOperationStatus({});
    m_exampleProgress.clear();
}

void MainWindow::showExampleReviewProgress()
{
    clearExampleReviewProgress();
    if (!m_offlineProject || m_exampleWorkspace.isEmpty() || !canUseV2BuildExport()
        || !m_v2LastGenerationError.isEmpty() || !m_v2EditorError.isEmpty()
        || QDir(m_workspacePathEdit->text()) != QDir(m_exampleWorkspace))
        return;
    const auto &compiled = *m_v2CompileContext;
    if (!EditorExample::matchesSourceDigest(compiled.sourceSha256)
        || !verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, nullptr))
        return;
    const auto example = EditorExample::pairedPaths(compiled.directory);
    if (!example || example->workspace != m_exampleWorkspace) return;
    const auto warning = exampleOutputWarning(*example);
    const auto status = m_v2View->operationStatus();
    if (!status.isEmpty() && status != warning) return;
    if (!warning.isEmpty()) {
        // A missing original folder may have been replaced in Output settings.
        const auto build = m_buildDirectoryEdit->text();
        const auto output = m_exportTargetEdit->text();
        if ((example->build.isEmpty() && !validateV2OutputPath(
                build, false, compiled.directory, compiled.canonicalDirectory, {}, nullptr))
            || (example->exportDirectory.isEmpty()
                && (!validateV2OutputPath(output, true, compiled.directory, compiled.canonicalDirectory, {}, nullptr)
                    || !QDir(output).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)))) {
            m_v2View->setOperationStatus(warning);
            return;
        }
        m_v2View->setOperationStatus({});
    }

    QJsonObject manifest;
    if (!verifyV2GeneratedWorkspace(m_exampleWorkspace, compiled.document, nullptr, &manifest)) return;
    const auto identity = v2ReviewSourceIdentity(compiled.sourceSha256, compiled.documentSha256,
                                                  compiled.coreIrSha256, compiled.unitIrSha256);
    // A rejection, missing review or manual edit is not a pending example step.
    const auto accepted = [&](const QString &node) -> std::optional<bool> {
        const auto session = ReviewStore::loadLatest(m_exampleWorkspace, node);
        if (!session || session->sourceIdentity != identity || session->versions.isEmpty()) return {};
        const auto &version = session->versions.last();
        if (version.generationId != QStringLiteral("example_") + node || version.files.size() != 1) return {};
        const auto batch = manifest.value("batches").toObject().value(version.generationId).toObject();
        if (batch.value("nodeId") != node || batch.value("model") != "offline-example"
            || batch.value("state") != "active") return {};
        const auto &file = version.files.first();
        const auto record = batch.value("files").toObject().value(file.relativePath).toObject();
        if (record.value("sha256") != file.candidateSha256) return {};
        if (record.value("state") == "pending") {
            const auto preview = GenerationService::previewCandidate(
                m_exampleWorkspace, version.generationId, node, file.relativePath);
            if (!preview || preview->candidateSha256 != file.candidateSha256) return {};
            return false;
        }
        if (!GenerationPlanDialog::accepted(m_exampleWorkspace, node, identity, session->id)) return {};
        return true;
    };
    const auto compute = accepted("compute");
    const auto result = accepted("result");
    if (!compute || !result) return;
    if (*compute && *result)
        m_exampleProgress = tr("Offline example — 2/2 accepted. Check Output settings, then build.");
    else if (*compute || *result)
        m_exampleProgress = tr("Offline example — 1/2 accepted. Next, choose %1.")
                                .arg((*compute ? m_reviewResult : m_reviewCompute)->text());
    else
        m_exampleProgress = tr("Offline example ready. Review Compute and Result on the toolbar, accept each file, then build.");
    m_v2View->setOperationStatus(m_exampleProgress);
}

void MainWindow::openOfflineExample(const QString &parentDirectory)
{
    if (!m_v2Operation.isEmpty() || isBackgroundBuildBusy()
        || m_plan || m_reviewDialog || m_v2Dialog || parentDirectory.isEmpty())
        return;
    if (!QFileInfo(m_v2ReaderEntry).isFile() || m_v2NodeExecutable.isEmpty()) {
        statusBar()->showMessage(tr("The example needs Node.js and the Blueprint reader. See the setup guide."));
        return;
    }
    QString error;
    if (!EditorExample::checkOutputParentDirectory(parentDirectory, &error,
            {m_workspaceBrowser->workspacePath(), m_workspacePathEdit->text(),
             m_buildDirectoryEdit->text(), m_exportTargetEdit->text()})) {
        statusBar()->showMessage(error);
        return;
    }
    // A cancelled transition must not create an unused example on disk.
    if (m_v2Mode && !confirmV2Transition([this, parentDirectory] { openOfflineExample(parentDirectory); }))
        return;
    const auto epoch = m_projectEpoch;
    const auto serial = m_v2LoadSerial;
    const auto interaction = m_v2InteractionEpoch;
    std::function<void()> discardSource;
    if (!m_workspaceBrowser->requestCanDiscardChanges(&discardSource) || epoch != m_projectEpoch
        || serial != m_v2LoadSerial || interaction != m_v2InteractionEpoch
        || !m_v2Operation.isEmpty() || m_buildService->isRunning() || m_runtime->isRunning()
        || m_plan || m_reviewDialog || m_v2Dialog || (!discardSource && m_workspaceBrowser->hasUnsavedChanges()))
        return;
    m_exampleConfirmedInteraction = interaction;
    const auto paths = EditorExample::create(parentDirectory, &error);
    if (!paths) {
        statusBar()->showMessage(error);
        return;
    }

    // Only the compile started by this load may seed the isolated example workspace.
    // Subsequent opens, recompiles and Save As must never import sample code.
    openV2Project(paths->project, paths->bundle);
    if (m_v2Operation != QLatin1String("load") || m_pendingV2Directory != paths->project)
        return;
    m_pendingExample.discardSource = std::move(discardSource);
    m_pendingExample.prepareReviews = [this, paths = *paths, loadSerial = m_v2LoadSerial, targetEpoch = m_projectEpoch + 1] {
        if (loadSerial != m_v2LoadSerial || targetEpoch != m_projectEpoch || !canUseV2BuildExport()
            || m_v2Directory != paths.project || m_v2CompileContext->sourceSha256 != EditorExample::sourceDigest())
            return;
        const auto &context = *m_v2CompileContext;
        const auto identity = v2ReviewSourceIdentity(context.sourceSha256, context.documentSha256,
                                                     context.coreIrSha256, context.unitIrSha256);
        QString detail;
        if (!EditorExample::prepareReviews(paths, context.document, identity, &detail)) {
            m_v2View->setOperationStatus(tr("Could not prepare the offline review. %1").arg(detail));
            return;
        }
        const auto warning = restoreProjectWorkspace();
        updateGenerationUi();
        if (warning.isEmpty())
            m_exampleProgress = tr("Offline example ready. Review Compute and Result on the toolbar, accept each file, then build.");
        m_v2View->setOperationStatus(warning.isEmpty() ? m_exampleProgress : warning);
    };
}

namespace {
bool readProjectUtf8(const QString &path, qsizetype limit, QString &text)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return false;
    const auto bytes = file.read(limit + 1);
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    text = decoder.decode(bytes);
    return file.error() == QFileDevice::NoError && bytes.size() <= limit && !decoder.hasError();
}

QString projectSourceIssue(const QString &directory, QJsonArray *locks = nullptr)
{
    QString error;
    if (!WorkspaceFilePolicy::validatePathSpelling(directory, &error)) return error;
    QString source;
    if (!readProjectUtf8(QDir(directory).filePath("blueprint.json"), 8 * 1024 * 1024, source))
        return MainWindow::tr("Cannot read blueprint.json as UTF-8 (limit: 8 MiB).");
    // This early check provides a clear diagnostic only. The reader remains authoritative.
    const auto document = QJsonDocument::fromJson(source.toUtf8()).object();
    if (locks) *locks = document["pluginLocks"].toArray();
    if (document.value("schemaVersion") == 1)
        return MainWindow::tr("Schema 1 projects are no longer supported. The original files were not modified.");
    return {};
}

QString readProjectRegistry(const QString &bundlePath, QJsonObject &registry)
{
    if (bundlePath.isEmpty()) {
        registry = QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}};
        return {};
    }
    QString error;
    if (!WorkspaceFilePolicy::validatePathSpelling(bundlePath, &error)) return error;
    if (!QFileInfo(bundlePath).isFile())
        return MainWindow::tr("Choose an existing trusted declaration file or leave the field empty.");
    QString text;
    if (!readProjectUtf8(bundlePath, 16 * 1024 * 1024, text))
        return MainWindow::tr("Cannot read the trusted declaration bundle.");
    QJsonParseError parse;
    const auto bundle = QJsonDocument::fromJson(text.toUtf8(), &parse).object();
    if (parse.error != QJsonParseError::NoError || !bundle.contains("descriptors") || !bundle.contains("trustedLocks"))
        return MainWindow::tr("Invalid trusted declaration bundle: descriptors and trustedLocks are required.");
    if (!bundle.value("descriptors").isArray() || !bundle.value("trustedLocks").isArray())
        return MainWindow::tr("In the trusted declaration file, descriptors and trustedLocks must both be arrays.");
    registry = bundle;
    return {};
}

bool strictV2LockMatch(const QJsonArray &projectLocks, const QJsonArray &trustedLocks)
{
    const auto validLock = [](const QJsonValue &value, QJsonObject &object, QString &id) {
        if (!value.isObject()) return false;
        const auto candidate = value.toObject();
        for (auto key : {"pluginId", "package", "version", "sha256", "pluginApiVersion"}) {
            const auto field = candidate.value(QLatin1String(key));
            if (!field.isString() || field.toString().isEmpty()) return false;
        }
        const auto digest = candidate.value(QStringLiteral("sha256")).toString();
        if (digest.size() != 64) return false;
        for (const auto c : digest)
            if (!QStringLiteral("0123456789abcdef").contains(c)) return false;
        id = candidate.value(QStringLiteral("pluginId")).toString();
        // Compare the complete lock object, including any extra fields, to stay strict.
        object = candidate;
        return true;
    };
    if (projectLocks.size() != trustedLocks.size()) return false;
    QVector<QPair<QString, QJsonObject>> left, right;
    for (const auto &value : projectLocks) {
        QJsonObject object;
        QString id;
        if (!validLock(value, object, id)) return false;
        for (const auto &entry : left) if (entry.first == id) return false;
        left.append({id, object});
    }
    for (const auto &value : trustedLocks) {
        QJsonObject object;
        QString id;
        if (!validLock(value, object, id)) return false;
        for (const auto &entry : right) if (entry.first == id) return false;
        right.append({id, object});
    }
    for (const auto &entry : left) {
        bool found = false;
        for (const auto &other : right) {
            if (other.first == entry.first && other.second == entry.second) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

QJsonObject matchingBuiltInRegistry(const QJsonArray &locks)
{
    if (locks.isEmpty()) return {};
    // Auto-restore only an exact, complete match against an embedded catalog.
    // A single matching Qt pin is insufficient, even for the default library.
    static const QList<QJsonObject> registries = [] {
        QList<QJsonObject> result;
        for (const auto &path : {BlueprintV2ProjectDialog::pipelineBundlePath(),
                                 BlueprintV2ProjectDialog::builtInBundlePath()}) {
            QJsonObject registry;
            if (readProjectRegistry(path, registry).isEmpty()) result.append(registry);
        }
        return result;
    }();
    for (const auto &registry : registries) {
        if (strictV2LockMatch(locks, registry.value(QStringLiteral("trustedLocks")).toArray()))
            return registry;
    }
    return {};
}

QString libraryReadOnlyHint(const QJsonObject &baseline, const QJsonObject &registry, const QString &fallback)
{
    // Read-only open intentionally skips the library. Use the loaded locks for
    // guidance only, without changing the empty registry or granting edits.
    if (!baseline["libraryMismatch"].toBool() || !registry["trustedLocks"].toArray().isEmpty()
        || !registry["descriptors"].toArray().isEmpty()) return fallback;
    const auto locks = baseline["readResult"].toObject()["document"].toObject()["pluginLocks"].toArray();
    if (matchingBuiltInRegistry(locks).isEmpty()) return fallback;
    return MainWindow::tr("Opened read-only without loading the built-in node library. Reopen the project with the built-in library to edit.");
}

bool readProjectPluginLocks(const QString &directory, QJsonArray &locks)
{
    if (directory.trimmed().isEmpty() || !QDir::isAbsolutePath(directory)
        || !WorkspaceFilePolicy::validatePathSpelling(directory))
        return false;
    const QFileInfo info(QDir(directory).filePath(QStringLiteral("blueprint.json")));
    constexpr qsizetype Limit = 8 * 1024 * 1024;
    if (!info.exists() || !info.isFile() || info.isSymLink() || info.size() > Limit)
        return false;
    QFile file(info.filePath());
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto bytes = file.read(Limit + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > Limit
        || bytes.startsWith(QByteArray::fromHex("efbbbf")))
        return false;
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    decoder.decode(bytes);
    if (decoder.hasError()) return false;
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) return false;
    const auto value = document.object().value(QStringLiteral("pluginLocks"));
    if (!value.isArray()) return false;
    locks = value.toArray();
    return true;
}

QJsonObject projectBuiltInRegistry(const QString &directory)
{
    QJsonArray locks;
    if (!readProjectPluginLocks(directory, locks)) return {};
    return matchingBuiltInRegistry(locks);
}

// Verify the content the reader actually loaded, not only the earlier directory scan.
bool loadedContentMatchesRegistry(const QJsonObject &reply, const QJsonObject &registry)
{
    const auto readResult = reply.value(QStringLiteral("readResult")).toObject();
    const auto sourceText = readResult.value(QStringLiteral("sourceText")).toString();
    if (sourceText.isEmpty() || sourceText.toUtf8().size() > 8 * 1024 * 1024) return false;
    QJsonParseError parse;
    const auto parsed = QJsonDocument::fromJson(sourceText.toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !parsed.isObject()) return false;
    const auto sourceLocksValue = parsed.object().value(QStringLiteral("pluginLocks"));
    if (!sourceLocksValue.isArray()) return false;
    const auto sourceLocks = sourceLocksValue.toArray();
    const auto documentLocks = readResult.value(QStringLiteral("document")).toObject()
                                   .value(QStringLiteral("pluginLocks")).toArray();
    const auto registryLocks = registry.value(QStringLiteral("trustedLocks")).toArray();
    return strictV2LockMatch(sourceLocks, documentLocks)
        && strictV2LockMatch(sourceLocks, registryLocks);
}
}

void MainWindow::openV2Project(const QString &input, const QString &bundlePath) {
    if (m_reviewDialog && !m_reviewDialog->isWindow()) {
        showWorkbenchReview();
        emit v2LoadFinished(false);
        return;
    }
    const auto located = ProjectPaths::locate(input);
    const auto directory = located.isEmpty() ? input : located;
    if(isV2WriteInFlight()||m_v2Operation=="preview"||m_v2Dialog)return;
    cancelV2Load();
    updateModePermissions();
    const auto failed = [this](const QString &error) { statusBar()->showMessage(tr("Cannot open project: %1").arg(error)); emit v2LoadFinished(false); };
    if (m_runtime->isRunning()) { failed(tr("Close the running application or click Stop first.")); return; }
    if (m_buildService->isRunning()) { failed(tr("Finish the active build before opening Blueprint.")); return; }
    if (isBackgroundBuildBusy()) { failed(tr("Finish the active deployment, export or environment operation before opening Blueprint.")); return; }
    QJsonObject registry;
    const auto sourceIssue = projectSourceIssue(directory);
    if (!sourceIssue.isEmpty()) { failed(sourceIssue); return; }
    bool strictLibrary = false;
    if (bundlePath.isEmpty()) {
        registry = projectBuiltInRegistry(directory);
        strictLibrary = !registry.isEmpty();
        if (registry.isEmpty())
            registry = QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}};
    } else {
        const auto bundleIssue = readProjectRegistry(bundlePath, registry);
        if (!bundleIssue.isEmpty()) { failed(bundleIssue); return; }
        strictLibrary = true;
    }
    startV2ProjectLoad(directory, registry, strictLibrary, false);
}

void MainWindow::openRecentV2Project(const QString &directory) {
    if (!m_openV2Action->isEnabled()) return;
    const auto located = ProjectPaths::locate(directory);
    const auto project = located.isEmpty() ? directory : located;
    if (!project.isEmpty() && projectSourceIssue(project).isEmpty()
        && !projectBuiltInRegistry(project).isEmpty()) {
        openV2Project(project);
        return;
    }
    chooseOpenV2Project(directory);
}

void MainWindow::relocateV2NodeLibrary() {
    if (!m_v2Mode || !m_v2Baseline.value(QStringLiteral("libraryMismatch")).toBool()
        || !m_v2Operation.isEmpty() || m_v2Dialog || isV2WriteInFlight()
        || m_buildService->isRunning() || m_runtime->isRunning())
        return;
    const QString directory = m_v2Directory;
    QJsonArray projectLocks;
    readProjectPluginLocks(directory, projectLocks);
    QStringList ids;
    for (const auto &value : projectLocks)
        ids << value.toObject().value(QStringLiteral("pluginId")).toString();
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("relocateNodeLibraryDialog"));
    dialog.setWindowTitle(tr("Relocate node library"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *guide = new QLabel(&dialog);
    guide->setObjectName(QStringLiteral("v2RelocateGuide"));
    guide->setTextFormat(Qt::PlainText);
    guide->setWordWrap(true);
    guide->setText(tr("This project's plugin locks (%1) do not match the current node library. Choose the trusted declaration JSON file that contains the exact same complete locks.")
                       .arg(ids.join(QStringLiteral(", "))));
    layout->addWidget(guide);
    auto *row = new QHBoxLayout;
    auto *bundle = new QLineEdit(&dialog);
    bundle->setObjectName(QStringLiteral("v2RelocateBundleEdit"));
    bundle->setPlaceholderText(tr("Choose a trusted declaration JSON file"));
    auto *browse = new QPushButton(tr("Browse..."), &dialog);
    browse->setObjectName(QStringLiteral("v2RelocateBundleBrowseButton"));
    row->addWidget(bundle, 1);
    row->addWidget(browse);
    layout->addLayout(row);
    auto *error = new QLabel(&dialog);
    error->setObjectName(QStringLiteral("v2RelocateError"));
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->hide();
    layout->addWidget(error);
    auto *buttons = new QDialogButtonBox(&dialog);
    auto *confirm = buttons->addButton(tr("Relocate"), QDialogButtonBox::AcceptRole);
    confirm->setObjectName(QStringLiteral("v2RelocateConfirmButton"));
    confirm->setProperty("role", "primary");
    auto *cancel = buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    cancel->setObjectName(QStringLiteral("v2RelocateCancelButton"));
    layout->addWidget(buttons);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getOpenFileName(&dialog, tr("Trusted declaration bundle"), {}, QStringLiteral("JSON (*.json)"));
        if (!path.isEmpty()) bundle->setText(path);
    });
    connect(bundle, &QLineEdit::textChanged, error, &QLabel::hide);
    QString selected;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto showError = [error](const QString &message) {
            error->setText(message);
            error->show();
        };
        QString pathError;
        if (!WorkspaceFilePolicy::validatePathSpelling(bundle->text(), &pathError)) {
            showError(pathError);
            bundle->setFocus();
            return;
        }
        QJsonObject registry;
        const auto issue = readProjectRegistry(bundle->text(), registry);
        if (!issue.isEmpty()) {
            showError(issue);
            bundle->setFocus();
            return;
        }
        if (!strictV2LockMatch(projectLocks, registry.value(QStringLiteral("trustedLocks")).toArray())) {
            showError(tr("The selected trusted declaration file does not match this project's complete plugin locks (version or hash mismatch). Choose the matching file."));
            bundle->setFocus();
            return;
        }
        selected = bundle->text();
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(620, 260);
    if (dialog.exec() != QDialog::Accepted || selected.isEmpty()) return;
    if (!m_v2Mode || m_v2Directory != directory) return;
    openV2Project(directory, selected);
}

void MainWindow::startV2ProjectLoad(const QString &directory, const QJsonObject &registry,
                                    bool strictLibrary, bool readOnlyFallback) {
    m_pendingV2Directory = normalizedProjectDirectory(directory);
    m_pendingV2Registry = registry;
    m_pendingV2StrictLibrary = strictLibrary;
    m_pendingV2ReadOnlyFallback = readOnlyFallback;
    m_v2Operation = QStringLiteral("load");
    updateModePermissions();
    statusBar()->showMessage(tr("Opening project…"));
    m_v2Reader->load(m_pendingV2Directory, registry);
}
void MainWindow::chooseOpenV2Project(const QString &suggestedDirectory) {
    if (m_v2Mode) ++m_v2InteractionEpoch;
    QDialog dialog(this); dialog.setObjectName("openV2ProjectDialog"); dialog.setWindowTitle(tr("Open Project"));
    auto *layout = new QFormLayout(&dialog);
    auto *directory = new QLineEdit(&dialog); directory->setObjectName("v2ProjectDirectoryEdit");
    directory->setPlaceholderText(tr("Project folder or blueprint.json"));
    directory->setText(suggestedDirectory);
    auto *bundle = new QLineEdit(&dialog); bundle->setObjectName("v2TrustedBundleEdit");
    auto *browse = new QPushButton(tr("Browse..."), &dialog), *trustBrowse = new QPushButton(tr("Browse..."), &dialog);
    auto *projectRow = new QWidget(&dialog); auto *pr = new QHBoxLayout(projectRow); pr->setContentsMargins(0,0,0,0); pr->addWidget(directory); pr->addWidget(browse);
    auto *bundleRow = new QWidget(&dialog); auto *br = new QHBoxLayout(bundleRow); br->setContentsMargins(0,0,0,0); br->addWidget(bundle); br->addWidget(trustBrowse);
    layout->addRow(tr("Project directory"), projectRow);     layout->addRow(tr("Trusted declaration bundle (optional)"), bundleRow);
    auto *builtIn = new QCheckBox(tr("Use the built-in Qt Widgets node library"), &dialog);
    builtIn->setObjectName("useBuiltInLibrary");
    layout->addRow(builtIn);
    connect(builtIn, &QCheckBox::toggled, bundleRow, &QWidget::setDisabled);
    auto *note = new QLabel(tr("Default: no plugins. The optional bundle is independent trusted metadata; it does not install or execute plugins."), &dialog); note->setWordWrap(true); layout->addRow(note);
    auto *libraryStatus = new QLabel(&dialog);
    libraryStatus->setObjectName("openProjectLibraryStatus");
    libraryStatus->setTextFormat(Qt::PlainText);
    libraryStatus->setWordWrap(true);
    libraryStatus->setProperty("role", "hint");
    layout->addRow(libraryStatus);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getExistingDirectory(&dialog, tr("Project directory"), directory->text());
        if (!path.isEmpty()) directory->setText(path);
    });
    connect(trustBrowse, &QPushButton::clicked, &dialog, [&] { auto path = QFileDialog::getOpenFileName(&dialog, tr("Trusted declaration bundle"), {}, "JSON (*.json)"); if (!path.isEmpty()) bundle->setText(path); });
    auto *issue = new QLabel(&dialog);
    issue->setObjectName("openProjectIssue");
    issue->setTextFormat(Qt::PlainText);
    issue->setWordWrap(true);
    issue->hide();
    layout->addRow(issue);
    auto *buttons = new QDialogButtonBox(&dialog); layout->addRow(buttons);
    auto *open = buttons->addButton(tr("Open"), QDialogButtonBox::AcceptRole);
    open->setObjectName("confirmOpenProjectButton");
    open->setProperty("role", "primary");
    open->setEnabled(!directory->text().trimmed().isEmpty());
    auto *openReadOnly = buttons->addButton(tr("Open read-only"), QDialogButtonBox::ActionRole);
    openReadOnly->setObjectName("openReadOnlyProjectButton");
    openReadOnly->setEnabled(!directory->text().trimmed().isEmpty());
    buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    bool autoCheckedBuiltIn = false;
    const auto refreshLibraryState = [&] {
        const auto project = BlueprintWelcomePanel::projectDirectoryForPath(directory->text());
        QJsonArray locks;
        const bool locksKnown = !project.isEmpty() && projectSourceIssue(project).isEmpty()
            && readProjectPluginLocks(project, locks);
        if (locksKnown && !matchingBuiltInRegistry(locks).isEmpty()) {
            if (!builtIn->isChecked()) {
                const QSignalBlocker blocked(builtIn);
                builtIn->setChecked(true);
                autoCheckedBuiltIn = true;
            }
            bundleRow->setDisabled(true);
            libraryStatus->setText(tr("The built-in Qt Widgets node library matches all plugin locks in this project and will be restored automatically."));
        } else {
            if (autoCheckedBuiltIn && builtIn->isChecked()) {
                const QSignalBlocker blocked(builtIn);
                builtIn->setChecked(false);
                bundleRow->setDisabled(false);
            }
            autoCheckedBuiltIn = false;
            if (!locksKnown)
                libraryStatus->clear();
            else if (locks.isEmpty())
                libraryStatus->setText(tr("This project has no plugin locks. It opens without plugins."));
            else
                libraryStatus->setText(tr("This project requires an external node library. Choose the matching trusted declaration JSON file to relocate it, or open read-only."));
        }
    };
    connect(directory, &QLineEdit::textChanged, &dialog, [open, openReadOnly, issue, refreshLibraryState](const QString &text) {
        open->setEnabled(!text.trimmed().isEmpty());
        openReadOnly->setEnabled(!text.trimmed().isEmpty());
        issue->hide();
        refreshLibraryState();
    });
    connect(bundle, &QLineEdit::textChanged, issue, &QLabel::hide);
    connect(builtIn, &QCheckBox::toggled, &dialog, [issue, &autoCheckedBuiltIn] {
        autoCheckedBuiltIn = false;
        issue->hide();
    });
    QString selectedDirectory;
    QJsonObject selectedRegistry;
    bool selectedReadOnly = false;
    const auto showIssue = [issue](const QString &message, QWidget *field) {
        issue->setText(message);
        issue->show();
        field->setFocus();
    };
    const auto projectDirectoryForOpen = [&]() -> QString {
        QString pathError;
        if (!WorkspaceFilePolicy::validatePathSpelling(directory->text(), &pathError)) {
            showIssue(pathError, directory);
            return {};
        }
        const auto project = BlueprintWelcomePanel::projectDirectoryForPath(directory->text());
        if (project.isEmpty()) {
            showIssue(tr("Choose a folder containing blueprint.json or select the file itself."), directory);
            return {};
        }
        QJsonArray locks;
        const auto sourceIssue = projectSourceIssue(project, &locks);
        if (!sourceIssue.isEmpty()) {
            showIssue(sourceIssue, directory);
            return {};
        }
        return project;
    };
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto project = projectDirectoryForOpen();
        if (project.isEmpty()) return;
        QJsonArray projectLocks;
        const bool locksKnown = readProjectPluginLocks(project, projectLocks);
        const QJsonObject emptyRegistry{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}};
        if (builtIn->isChecked()) {
            const auto bundlePath = BlueprintV2ProjectDialog::builtInBundleFor(projectLocks);
            const auto bundleIssue = readProjectRegistry(bundlePath, selectedRegistry);
            if (!bundleIssue.isEmpty()) {
                showIssue(bundleIssue, builtIn);
                return;
            }
            if (locksKnown && !projectLocks.isEmpty()
                && !strictV2LockMatch(projectLocks, selectedRegistry.value(QStringLiteral("trustedLocks")).toArray()))
                selectedReadOnly = true;
        } else if (!bundle->text().isEmpty()) {
            // Read only on explicit confirmation. Never use the library selected for another project.
            const auto bundleIssue = readProjectRegistry(bundle->text(), selectedRegistry);
            if (!bundleIssue.isEmpty()) {
                showIssue(bundleIssue, bundle);
                return;
            }
            if (locksKnown && !projectLocks.isEmpty()
                && !strictV2LockMatch(projectLocks, selectedRegistry.value(QStringLiteral("trustedLocks")).toArray())) {
                showIssue(tr("The selected trusted declaration file does not match this project's plugin locks (version or hash mismatch). Choose the matching file, or use Open read-only."), bundle);
                return;
            }
        } else {
            selectedRegistry = emptyRegistry;
            selectedReadOnly = !locksKnown || !projectLocks.isEmpty();
        }
        selectedDirectory = project;
        dialog.accept();
    });
    connect(openReadOnly, &QPushButton::clicked, &dialog, [&] {
        const auto project = projectDirectoryForOpen();
        if (project.isEmpty()) return;
        selectedDirectory = project;
        selectedRegistry = QJsonObject{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}};
        selectedReadOnly = true;
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    refreshLibraryState();
    dialog.resize(680, 330);
    if (dialog.exec() != QDialog::Accepted || selectedDirectory.isEmpty() || !m_openV2Action->isEnabled())
        return;
    cancelV2Load();
    startV2ProjectLoad(selectedDirectory, selectedRegistry, true, selectedReadOnly);
}
void MainWindow::updateModePermissions() {
    // Opening the project folder does not require a compilable blueprint.
    // updateGenerationUi separately guards Build, Export and Run.
    m_buildDockAction->setEnabled(m_v2Operation.isEmpty());
    m_buildDock->widget()->setEnabled(m_v2Operation.isEmpty());
    m_menuUndoAction->setEnabled(canUndoV2());
    m_menuRedoAction->setEnabled(canRedoV2());
    m_workspaceBrowser->setReadOnly(m_v2Mode || m_exportInFlight || m_buildEnvironmentPreparing); updateGenerationUi();
    const bool busy = !m_v2Operation.isEmpty() || m_v2Dialog;
    const bool backgroundBusy = isBackgroundBuildBusy();
    const bool canOpenProject = !busy && !backgroundBusy && !m_reviewDialog;
    const bool editable = m_v2Mode && m_v2Baseline["writable"].toBool() && !m_v2Uncertain;
    const QString policy = m_v2Baseline.value(QStringLiteral("readOnlyReason")).toString();
    m_saveProjectAction->setEnabled(editable && !busy && isV2SemanticModified());
    const bool libraryMismatch = m_v2Mode && m_v2Baseline.value(QStringLiteral("libraryMismatch")).toBool();
    m_v2View->setEditState(editable, busy, m_v2Uncertain
        ? tr("Save outcome unknown; explicit reload required")
        : libraryMismatch
            ? libraryReadOnlyHint(m_v2Baseline, m_v2Registry,
                  tr("Node library does not match this project; relocate the matching trusted library to edit"))
            : policy.isEmpty() ? QString() : tr("Directory protection prevents editing (%1)").arg(policy));
    if (m_relocateLibraryAction) {
        m_relocateLibraryAction->setVisible(libraryMismatch);
        m_relocateLibraryAction->setEnabled(libraryMismatch && canOpenProject);
    }
    m_v2View->setEditorState(editable && !busy, canUndoV2(), canRedoV2(), m_v2EditorError);
    const bool missingInput = m_v2CompileState == V2CompileState::Failed
        && m_v2CompileErrorCode == QLatin1String("QT_DATA_INPUT_UNBOUND")
        && !isV2SemanticModified() && !m_v2Uncertain && !busy;
    m_v2View->setGenerationCapability(canUseV2BuildExport(), compileHint(),
                                      missingInput ? m_v2CompileDiagnostic : QJsonObject{});
    updateV2LayoutUi();
}

bool MainWindow::snapshotProject(const QString &workspace, const QString &name, QString *error)
{
    if (isOfflineContext(workspace)) return true;
    if (!workspace.isEmpty()
        && !validateV2OutputPath(workspace, false, m_v2Directory, m_v2CanonicalDirectory,
                                 tr("Generated workspace"), error)) return false;
    ProjectHistory::Store store(m_v2Directory, workspace, m_v2BaselineSha256);
    QString reason;
    if (store.save(name, {}, false, &reason)) return true;
    return WorkspaceIo::fail(error, tr("Could not save an automatic project version. %1").arg(reason));
}

void MainWindow::showProjectHistory()
{
    if (!m_projectHistoryAction->isEnabled()) return;
    if (isModified() || m_workspaceBrowser->hasUnsavedChanges()) {
        const auto message = tr("Save blueprint, layout and source changes before opening project history.");
        statusBar()->showMessage(message);
        m_v2View->setOperationStatus(message);
        return;
    }
    const auto workspace = m_workspacePathEdit->text();
    QString error;
    if (!workspace.isEmpty()
        && !validateV2OutputPath(workspace, false, m_v2Directory, m_v2CanonicalDirectory,
                                 tr("Generated workspace"), &error)) {
        m_v2View->setOperationStatus(error);
        return;
    }
    const auto current = [this, workspace, epoch = m_projectEpoch, document = m_v2DocumentEpoch] {
        return m_projectHistoryAction->isEnabled() && !isModified() && !m_workspaceBrowser->hasUnsavedChanges()
            && workspace == m_workspacePathEdit->text() && epoch == m_projectEpoch && document == m_v2DocumentEpoch;
    };
    ProjectHistoryDialog history(m_v2Directory, workspace, m_v2BaselineSha256, current, this);
    if (history.exec() != QDialog::Accepted || history.restoredBlueprint().isEmpty() || !current()) return;
    // History never supplies executable plugins or trust declarations. Apply
    // the same Reader validation and active registry used for the original.
    startV2ProjectLoad(history.restoredBlueprint(), m_v2Registry);
}

bool MainWindow::saveProject()
{
    if(!m_v2Mode||!m_v2Operation.isEmpty()||m_v2Dialog||m_v2Uncertain||!m_v2Baseline["writable"].toBool()||m_v2Edits.isEmpty())return false;
    const QString acceptedSource = v2AcceptedSourceText();
    if (acceptedSource.isEmpty()) return false;
    // A stale source belongs to the Reader's existing compare-and-save flow.
    // Do not archive it as if it were the document the user opened.
    QString historyError;
    if (verifyV2DiskBlueprintUnchanged(m_v2Directory, m_v2BaselineSourceText, m_v2BaselineSha256, nullptr)
        && !snapshotProject(m_workspacePathEdit->text(), tr("Before saving the blueprint"), &historyError)) {
        historyError += tr(" Use Save As to keep the edited blueprint in a new directory.");
        m_v2View->setOperationStatus(historyError);
        statusBar()->showMessage(historyError);
        return false;
    }
    m_pendingV2SaveSourceText = acceptedSource;
    m_pendingV2SaveExpectedSha256 = WorkspaceIo::sha256(acceptedSource.toUtf8());
    invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
    m_v2Operation="save";updateModePermissions();statusBar()->showMessage(tr("Saving Blueprint…"));m_v2View->setOperationStatus(statusBar()->currentMessage());
    m_v2Reader->save(m_v2Directory,m_v2Baseline["readResult"].toObject()["sourceText"].toString(),m_v2Baseline["result"].toObject()["sha256"].toString(),m_v2Edits,m_v2Registry);return true;
}

bool MainWindow::saveProjectAs(const QString &directory)
{
    if (m_reviewDialog && !m_reviewDialog->isWindow()) return false;
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog || m_v2Uncertain
        || !m_v2Baseline.value(QStringLiteral("writable")).toBool()
        || isBackgroundBuildBusy()) {
        return false;
    }
    const QString acceptedSource = v2AcceptedSourceText();
    if (directory.trimmed().isEmpty() || acceptedSource.isEmpty())
        return false;
    QString pathError;
    if (!WorkspaceFilePolicy::validatePathSpelling(directory, &pathError)) {
        statusBar()->showMessage(pathError);
        m_v2View->setOperationStatus(pathError);
        return false;
    }
    const auto root = ProjectPaths::managedRoot(m_v2Directory);
    QStringList outputs{m_workspaceBrowser->workspacePath(), m_workspacePathEdit->text(),
                        m_buildDirectoryEdit->text(), m_exportTargetEdit->text()};
    if (m_deployTargetEdit) outputs << m_deployTargetEdit->text();
    if (m_deployService) outputs << m_deployService->activeTargetDirectory();
    if (m_buildService) outputs << m_buildService->activeBuildDirectory();
    if (!root.isEmpty())
        outputs << QDir(root).filePath("workspace") << QDir(root).filePath("build");
    for (const auto &output : outputs) {
        if (QDir::isAbsolutePath(output)
            && (pathsOverlap(directory, output) || overlapsByFileIdentity(directory, output))) {
            const auto issue = tr("Choose a folder outside the workspace, build, export and deployment directories for Save As.");
            statusBar()->showMessage(issue);
            m_v2View->setOperationStatus(issue);
            return false;
        }
    }
    const auto epoch = m_projectEpoch;
    const auto interaction = m_v2InteractionEpoch;
    if (!m_workspaceBrowser->requestCanDiscardChanges() || epoch != m_projectEpoch
        || interaction != m_v2InteractionEpoch || !m_v2Operation.isEmpty())
        return false;
    ++m_v2InteractionEpoch;
    m_pendingV2SaveAsDirectory = normalizedProjectDirectory(directory);
    m_pendingV2SaveAsSourceText = acceptedSource;
    m_pendingV2SaveAsExpectedSha256 = WorkspaceIo::sha256(acceptedSource.toUtf8());
    m_v2View->cancelActiveDrag();
    m_pendingV2SaveAsLayout = m_v2View->exportLayout();
    m_v2Operation = QStringLiteral("save-as");
    updateModePermissions();
    statusBar()->showMessage(tr("Saving Blueprint as…"));
    if (m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
    m_v2Reader->saveAs(m_pendingV2SaveAsDirectory, acceptedSource, m_v2Registry);
    return true;
}

QString MainWindow::projectDirectory() const { return m_v2Directory; }

bool MainWindow::isModified() const
{
    return isV2SemanticModified() || isV2LayoutModified();
}

void MainWindow::updateProjectTitle()
{
    QString title = tr("Blueprint Editor");
    if (m_v2Mode) {
        const QString name = m_v2Accepted["readResult"].toObject()["document"].toObject()["projectName"].toString();
        title += QStringLiteral(" — ") + name;
        m_workbench->setProjectName(name);
        if (!m_v2Baseline["writable"].toBool()) title += tr(" (read-only)");
        if (isModified()) title += QStringLiteral(" *");
    }
    setWindowTitle(title);
}

bool MainWindow::chooseSaveProjectDirectory()
{
    const QString initial = m_v2Directory;
    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Save blueprint project as"),
        initial.isEmpty() ? QDir::currentPath() : initial);
    return !directory.isEmpty() && saveProjectAs(directory);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_exportInFlight) {
        statusBar()->showMessage(tr("Exporting project..."));
        event->ignore();
        return;
    }
    if (m_buildEnvironmentPreparing) {
        statusBar()->showMessage(tr("Preparing the Visual Studio build environment..."));
        event->ignore();
        return;
    }
    if (m_detectInFlight) {
        statusBar()->showMessage(tr("Detecting installed toolchains..."));
        event->ignore();
        return;
    }
    if (m_buildService->isRunning()) {
        statusBar()->showMessage(tr("Wait for the current build to finish before closing."));
        event->ignore();
        return;
    }
    if (m_deployService && m_deployService->isRunning()) {
        statusBar()->showMessage(tr("Wait for the current deployment to finish before closing."));
        event->ignore();
        return;
    }
    if (m_runtime->isRunning()) {
        statusBar()->showMessage(tr("Close the running application or click Stop first."));
        event->ignore();
        return;
    }
    if (isV2WriteInFlight()) { event->ignore(); return; }
    if (m_v2Operation == QStringLiteral("load")) {
        cancelV2Load();
        statusBar()->clearMessage();
        updateModePermissions();
    }
    if (m_v2Mode && !confirmV2Transition([this] { close(); })) {
        event->ignore();
        return;
    }
    // A cancelled close must preserve both source drafts and the mounted
    // review. Only release them once every owner has approved the transition.
    std::function<void()> discardSource;
    if (!m_workspaceBrowser->requestCanDiscardChanges(&discardSource)) {
        event->ignore();
        return;
    }
    if (m_reviewDialog && !m_reviewDialog->isWindow()) {
        if (!m_reviewDialog->close()) {
            showWorkbenchReview();
            event->ignore();
            return;
        }
        // Delete-on-close is deferred. Closing the editor cannot confirm a
        // follow-up request or prompt twice for the same review draft.
        if (m_reviewDialog) QObject::disconnect(m_reviewDialog, nullptr, this, nullptr);
        m_reviewDialog.clear();
    }
    if (discardSource) discardSource();
    if (m_workspaceBrowser->hasUnsavedChanges()) {
        event->ignore();
        return;
    }
    saveOutputLayout();
    resetProjectGenerationContext();
    cancelV2Catalog();
    cancelV2Compile();
    cancelV2Load();
    event->accept();
}

void MainWindow::resetProjectGenerationContext()
{
    m_plan.reset();
    m_v2CheckMessage.clear();
    m_buildLog->clear();
    invalidateBuild();
    m_offlineProject = false;
    m_checkedWorkspace.clear();
    m_offlineWorkspace = false;
    m_exampleWorkspace.clear();
    m_openBuildFolder->hide();
    m_lastBuildDirectory.clear();
    clearCompletedExport();
    ++m_projectEpoch;
    cancelV2Compile();
    m_reviewRegenerating = false;
    m_v2ActiveGeneration.reset();
    m_v2ReviewContext.reset();
    m_v2LastGenerationError.clear();
    clearV2BlueprintWatcher();
    m_generationSnapshot = {};
    m_generationNodeId.clear();
    m_reviewsInWorkbench = false;
    m_generationUiPhase = GenerationController::Phase::Idle;
    m_generationCompletedCount = 0;
    m_generationTotalCount = 0;
    m_generationProgressDetail.clear();
    m_generationActiveModel.clear();
    m_generationActiveOrigin.clear();
    m_generationLastFromCache = false;
    m_generationLastDispatched = false;
    m_generationProgressDismissed = false;
    m_pendingReviewCount = 0;
    m_firstPendingNodeId.clear();
    m_firstPendingModel.clear();
    m_retryContext.reset();
    if (m_reviewDialog) {
        const auto dialog = m_reviewDialog;
        QObject::disconnect(dialog, nullptr, this, nullptr);
        m_reviewDialog = nullptr;
        dialog->invalidateContext();
        // An invalidated review with unsaved text must stay available for copying or discard.
        dialog->close();
    }
    m_generationController->resetContext();
    updateGenerationUi();
}

QString MainWindow::currentLanguage() const
{
    return m_currentLanguage;
}

bool MainWindow::setLanguage(const QString &languageCode)
{
    return applyLanguage(languageCode, true);
}

bool MainWindow::applyLanguage(const QString &languageCode, bool persist)
{
    if (languageCode != QStringLiteral("en") && languageCode != QStringLiteral("zh_CN")) {
        return false;
    }

    const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
    if (languageCode != m_currentLanguage) {
        if (languageCode == QStringLiteral("zh_CN")) {
            if (!m_translator.load(QStringLiteral(":/i18n/BlueprintEditor_zh_CN.qm"))) {
                return false;
            }
            m_currentLanguage = languageCode;
            qApp->installTranslator(&m_translator);
        } else {
            m_currentLanguage = languageCode;
            qApp->removeTranslator(&m_translator);
        }
    }

    if (persist) {
        QSettings().setValue(QStringLiteral("ui/language"), m_currentLanguage);
    }
    updateLanguageActions();
    retranslateUi();
    return true;
}

void MainWindow::setTheme(EditorTheme::Theme theme)
{
    applyTheme(theme, true);
}

void MainWindow::applyTheme(EditorTheme::Theme theme, bool persist)
{
    const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
    m_theme = theme;
    EditorTheme::setTheme(*qApp, theme);
    m_logHighlight->rehighlight();

    if (m_v2View) m_v2View->refreshPresentation();
    if (m_generationProgress) m_generationProgress->refreshTheme();

    if (persist) {
        QSettings().setValue(QStringLiteral("ui/theme"),
                             theme == EditorTheme::Theme::Dark ? QStringLiteral("dark")
                                                               : QStringLiteral("light"));
    }
    updateThemeActions();
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
    }
}

void MainWindow::updateLanguageActions()
{
    m_englishLanguageAction->setChecked(m_currentLanguage == QStringLiteral("en"));
    m_chineseLanguageAction->setChecked(m_currentLanguage == QStringLiteral("zh_CN"));
}

void MainWindow::updateThemeActions()
{
    m_lightThemeAction->setChecked(m_theme == EditorTheme::Theme::Light);
    m_darkThemeAction->setChecked(m_theme == EditorTheme::Theme::Dark);
}

void MainWindow::retranslateUi()
{
    m_welcome->retranslateUi();
    m_homeAction->setText(tr("Home"));
    if (m_generationProgress) m_generationProgress->retranslateUi();
    m_planAction->setText(tr("Generation plan..."));
    m_checkAction->setText(tr("Save and check"));
    m_prepareOutputAction->setText(tr("Prepare output folders..."));
    m_runAction->setText(tr("Run..."));
    m_stopAction->setText(tr("Stop"));
    m_reviewCompute->setText(tr("Review Compute"));
    m_reviewResult->setText(tr("Review Result"));
    if (m_v2View && !m_exampleProgress.isEmpty() && m_v2View->operationStatus() == m_exampleProgress)
        showExampleReviewProgress();
    if (!m_v2CheckMessage.isEmpty() && (m_v2CompileContext || !m_v2CompileErrorCode.isEmpty())) {
        const auto previous = m_v2CheckMessage;
        if (m_v2CheckGuidance)
            m_v2CheckMessage = compileHint();
        else
            m_v2CheckMessage = !m_v2CompileErrorCode.isEmpty() ? tr("Check failed: %1").arg(compileHint())
                : tr("Check passed. The blueprint is ready for generation.");
        if (statusBar()->currentMessage() == previous) statusBar()->showMessage(m_v2CheckMessage);
        if (m_v2View->operationStatus() == previous) m_v2View->setOperationStatus(m_v2CheckMessage);
    }
    m_advancedBuild->setText(tr("Advanced settings"));
    if (m_buildAndRunProjectButton) {
        m_buildAndRunProjectButton->setText(tr("Build and Run"));
        m_buildAndRunProjectButton->setToolTip(tr("Build the generated application, then confirm before running it"));
    }
    if (m_newBuildDirectoryButton) m_newBuildDirectoryButton->setText(tr("New folder"));
    if (m_newBuildDirectoryButton)
        m_newBuildDirectoryButton->setToolTip(tr("Suggest a new empty build directory name without deleting existing files"));
    m_detectBuildEnvironmentButton->setText(tr("Detect"));
    m_detectBuildEnvironmentButton->setToolTip(tr("Detect installed CMake, Qt6 kits, Visual Studio, MinGW, Ninja and windeployqt without downloading or changing the system"));
    m_buildPresetCombo->setToolTip(tr("Select a recommended or detected toolchain combination to fill the fields below"));
    m_openProjectFolder->setText(tr("Open folder"));
    m_copyProjectPath->setText(tr("Copy path"));
    setFormLabel(m_buildForm, m_generatorEdit, tr("Generator"));
    setFormLabel(m_buildForm, m_qtPrefixEdit->parentWidget(), tr("Qt installation"));
    setFormLabel(m_buildForm, m_buildConfigurationCombo, tr("Build configuration"));
    setFormLabel(m_buildForm, m_generatorPlatformEdit, tr("Generator platform"));
    setFormLabel(m_buildForm, m_buildPresetCombo->parentWidget(), tr("Detected toolchain"));
    setFormLabel(m_buildForm, m_buildEnvironmentStatus, tr("Environment status"));
    setFormLabel(m_buildForm, m_ninjaPathEdit->parentWidget(), tr("Ninja executable"));
    setFormLabel(m_buildForm, m_mingwBinDirEdit->parentWidget(), tr("MinGW bin"));
    setFormLabel(m_buildForm, m_vsInstallationPathEdit->parentWidget(), tr("Visual Studio"));
    setFormLabel(m_buildForm, m_windeployqtEdit->parentWidget(), tr("windeployqt"));
    setFormLabel(m_buildForm, m_deployTargetEdit->parentWidget(), tr("Deploy folder"));
    m_buildConfigurationCombo->setToolTip(tr("Debug or Release for Visual Studio multi-config builds; also sets CMAKE_BUILD_TYPE for single-config generators."));
    m_generatorPlatformEdit->setToolTip(tr("Visual Studio platform argument such as x64, Win32 or ARM64. Leave empty to derive it from the Qt6 kit."));
    m_ninjaPathEdit->setToolTip(tr("Optional full path to ninja.exe. Detected from PATH, Qt Tools or Visual Studio when empty."));
    m_mingwBinDirEdit->setToolTip(tr("Optional MinGW bin directory containing g++.exe and mingw32-make.exe."));
    m_vsInstallationPathEdit->setToolTip(tr("Optional Visual Studio installation directory containing VC/Auxiliary/Build/vcvarsall.bat."));
    m_windeployqtEdit->setToolTip(tr("Optional windeployqt.exe from the matched Qt6 kit used for runtime deployment."));
    m_deployProjectButton->setText(tr("Deploy runtime"));
    m_deployProjectButton->setToolTip(tr("Copy the verified application and matching Qt runtime files into a new empty folder. Keep the Qt license notices."));
    m_deployTargetEdit->setPlaceholderText(tr("New or empty folder for the deployed application"));
    m_browseDeploy->setText(tr("Browse..."));
    for (auto *button : {m_ninjaPathEdit->parentWidget()->findChild<QPushButton *>(QStringLiteral("browseNinjaButton")),
                         m_mingwBinDirEdit->parentWidget()->findChild<QPushButton *>(QStringLiteral("browseMinGWButton")),
                         m_vsInstallationPathEdit->parentWidget()->findChild<QPushButton *>(QStringLiteral("browseVsButton")),
                         m_windeployqtEdit->parentWidget()->findChild<QPushButton *>(QStringLiteral("browseWindeployqtButton")),
                         m_qtPrefixEdit->parentWidget()->findChild<QPushButton *>(QStringLiteral("browseQtButton")),
                         m_cmakeExecutableEdit->parentWidget()->findChild<QPushButton *>(QStringLiteral("browseCmakeButton")),
                         m_browseDeploy}) {
        if (button) button->setText(tr("Browse..."));
    }
    m_openBuildFolder->setText(tr("Open build folder"));
    m_openExportFolder->setText(tr("Open export folder"));
    m_offlineExampleAction->setText(BlueprintWelcomePanel::tr("Try the offline example..."));
    m_newV2Action->setText(tr("New Project..."));
    m_openV2Action->setText(tr("Open Project..."));
    m_saveV2LayoutAction->setText(tr("Save Layout"));
    updateV2LayoutUi();
    updateProjectTitle();
    m_fileMenu->setTitle(tr("File"));
    m_recentMenu->setTitle(tr("Recent projects"));
    m_checkAction->setIconText(tr("Check"));
    m_planAction->setIconText(GenerationPlanDialog::tr("Generation plan"));
    m_runAction->setIconText(tr("Run"));
    m_saveProjectAction->setText(tr("Save"));
    m_projectHistoryAction->setText(tr("Project history..."));
    m_saveProjectAsAction->setText(tr("Save As..."));
    if (m_relocateLibraryAction)
        m_relocateLibraryAction->setText(tr("Relocate node library..."));
    m_blueprintToolbar->setWindowTitle(tr("Blueprint"));
    m_editMenu->setTitle(tr("Edit"));
    m_menuUndoAction->setText(tr("Undo"));
    m_menuRedoAction->setText(tr("Redo"));
    for (auto *action : {m_newV2Action, m_openV2Action, m_saveProjectAction, m_menuUndoAction, m_menuRedoAction})
        action->setToolTip(tr("%1 (%2)").arg(action->text(), action->shortcut().toString(QKeySequence::NativeText)));
    m_viewMenu->setTitle(tr("View"));
    m_aiMenu->setTitle(tr("AI"));
    m_aiSettingsAction->setText(tr("AI Settings..."));
    m_suggestBlueprintAction->setText(tr("Describe a blueprint change..."));
    m_generateAction->setText(tr("Generate runtime module"));
    m_generateAction->setIconText(tr("Generate selected"));
    m_cancelGenerationAction->setText(tr("Cancel generation"));
    m_resumeReviewAction->setText(tr("Resume review"));
    updateModePermissions();
    m_languageMenu->setTitle(tr("Language"));
    m_englishLanguageAction->setText(tr("English"));
    m_chineseLanguageAction->setText(tr("Chinese"));
    m_themeMenu->setTitle(tr("Theme"));
    m_lightThemeAction->setText(tr("Light"));
    m_darkThemeAction->setText(tr("Dark"));

    m_buildDock->setWindowTitle(tr("Build and export"));
    m_copyBuildLog->setText(tr("Copy log"));
    m_clearBuildLog->setText(tr("Clear log"));
    m_workspaceDock->setWindowTitle(tr("Workspace Editor"));
    m_workspaceDockAction->setText(tr("Workspace Editor"));
    m_buildDockAction->setText(tr("Build and export"));
    m_buildDockAction->setIconText(tr("Output settings"));
    m_buildDockAction->setToolTip(tr("Show or hide workspace paths, CMake options and build output"));
    if (m_showNextStepAction)
        m_showNextStepAction->setText(tr("Show next step guidance"));
    if (m_dismissNextStepButton) {
        m_dismissNextStepButton->setToolTip(tr("Hide next step guidance"));
        m_dismissNextStepButton->setAccessibleName(tr("Hide next step guidance"));
    }
    if (m_restoreWorkspaceButton) {
        m_restoreWorkspaceButton->setText(tr("Restore original workspace"));
        m_restoreWorkspaceButton->setToolTip(tr("Switch back to this project's original workspace without sending AI requests"));
    }
    if (m_directoryPurposeLabel)
        m_directoryPurposeLabel->setText(WorkflowGuidance::directoryPurposeText());
    m_resetLayoutAction->setText(tr("Reset Layout"));
    updateOutputPathHints();
    m_cmakeExecutableEdit->setToolTip(tr("Use CMake 3.22 or later from PATH, or enter its full executable path."));
    m_generatorEdit->setToolTip(tr("For Ninja, add the directory containing ninja to PATH before opening the editor."));
    m_qtPrefixEdit->setToolTip(tr("Choose the Qt 6 kit root containing lib/cmake/Qt6/Qt6Config.cmake."));
    m_browseWorkspaceButton->setToolTip(tr("Choose an existing workspace directory"));
    m_configureArgumentsEdit->setPlaceholderText(
        tr("For example: -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.x/mingw_64"));
    const auto labelDirectory = [this](QLineEdit *field, QPushButton *browse, const QString &label) {
        setFormLabel(m_buildForm, field->parentWidget(), label);
        field->setAccessibleName(label);
        browse->setText(tr("Browse..."));
        browse->setAccessibleName(browse->text() + QStringLiteral(" — ") + label);
    };
    labelDirectory(m_workspacePathEdit, m_browseWorkspaceButton, tr("Workspace root"));
    labelDirectory(m_buildDirectoryEdit, m_browseBuild, tr("Build directory"));
    labelDirectory(m_exportTargetEdit, m_browseExport, tr("Empty export directory"));
    setFormLabel(m_buildForm, m_cmakeExecutableEdit->parentWidget(), tr("CMake executable"));
    setFormLabel(m_buildForm, m_configureArgumentsEdit, tr("Configure arguments"));
    m_buildProjectButton->setText(tr("Build"));
    m_diagnoseBuild->setText(tr("Diagnose build…"));
    m_exportProjectButton->setText(tr("Export project"));
    m_toolbarBuildAction->setText(tr("Build"));
    m_toolbarExportAction->setText(tr("Export"));
    m_buildLog->setPlaceholderText(tr("Configure, build, and export output appears here."));

    // The check result was already translated above. Retire only messages
    // that still belong to the previous language.
    if (statusBar()->currentMessage() != m_v2CheckMessage)
        statusBar()->clearMessage();
}

void MainWindow::setBuildToolConfiguration(const QString &cmakeExecutable,
                                           const QStringList &configureArguments,
                                           const QStringList &buildArguments)
{
    m_cmakeExecutableEdit->setText(cmakeExecutable);
    m_configureArgumentsEdit->setText(encodeCommandArguments(configureArguments));
    m_buildArguments = buildArguments;
}

QString MainWindow::selectedV2NodeId() const
{
    if (!m_v2Mode || !m_v2View || !m_v2CompileContext) {
        return {};
    }
    const int index = m_v2View->selectedSourceIndex();
    if (index < 0) {
        return {};
    }
    const QJsonArray nodes = m_v2Accepted.value(QStringLiteral("readResult")).toObject()
                                 .value(QStringLiteral("nodes")).toArray();
    if (index >= nodes.size()) {
        return {};
    }
    const QString nodeId = nodes.at(index).toObject().value(QStringLiteral("nodeId")).toString();
    if (nodeId.isEmpty()) {
        return {};
    }
    int occurrences = 0;
    for (const QJsonValue &entry : nodes) {
        if (entry.toObject().value(QStringLiteral("nodeId")).toString() == nodeId) {
            ++occurrences;
        }
    }
    if (occurrences != 1) {
        return {};
    }
    for (const BlueprintNode &node : m_v2CompileContext->document.nodes) {
        if (node.id == nodeId) {
            return nodeId;
        }
    }
    return {};
}

void MainWindow::invalidateV2GenerationContext(const QString &reason, bool clearCompiledPlan, bool showFeedback)
{
    m_plan.reset();
    m_retryContext.reset();
    invalidateBuild();
    if (clearCompiledPlan) {
        ++m_v2SemanticEpoch;
        cancelV2Compile();
        m_v2CompileContext.reset();
        if (m_v2Uncertain) {
            m_v2CompileState = V2CompileState::Uncertain;
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
        } else if (isV2SemanticModified()) {
            // Retire the check for the previous snapshot, preserving newer feedback.
            if (!m_v2CheckMessage.isEmpty()) {
                if (statusBar()->currentMessage() == m_v2CheckMessage) statusBar()->clearMessage();
                if (m_v2View && m_v2View->operationStatus() == m_v2CheckMessage)
                    m_v2View->setOperationStatus({});
                m_v2CheckMessage.clear();
            }
            m_v2CompileState = V2CompileState::UnsavedDraft;
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
        } else if (!reason.isEmpty()) {
            m_v2CompileState = V2CompileState::Failed;
            m_v2CompileError = reason;
            m_v2CompileErrorCode.clear();
        } else {
            m_v2CompileState = V2CompileState::None;
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
        }
    }
    const bool wasGenerating = m_generationController->state() == GenerationController::State::Generating;
    const bool wasRegenerating = m_reviewRegenerating;
    m_reviewRegenerating = false;
    m_v2ActiveGeneration.reset();
    m_v2ReviewContext.reset();
    clearV2BlueprintWatcher();
    if (m_reviewDialog) {
        if (wasRegenerating) {
            m_reviewDialog->handleRegenerationCancelled();
        }
        m_reviewDialog->invalidateContext();
    }
    if (m_generationController->state() == GenerationController::State::Generating
        || m_generationController->state() == GenerationController::State::Success) {
        m_generationController->invalidateContext(BlueprintDocument{}, QString());
    }
    if (showFeedback && !reason.isEmpty()) {
        m_v2LastGenerationError = reason;
        m_generationUiPhase = GenerationController::Phase::Failed;
        m_generationProgressDetail = GenerationController::sanitizeSafeText(reason);
        m_generationProgressDismissed = false;
        statusBar()->showMessage(reason);
        if (m_v2View) {
            m_v2View->setOperationStatus(reason);
        }
    } else if (!reason.isEmpty()) {
        m_generationUiPhase = GenerationController::Phase::Failed;
        m_generationProgressDetail = GenerationController::sanitizeSafeText(reason);
    } else if (wasGenerating) {
        m_generationUiPhase = GenerationController::Phase::Cancelled;
        m_generationProgressDetail.clear();
    } else {
        m_generationUiPhase = GenerationController::Phase::Idle;
        m_generationProgressDetail.clear();
        m_generationLastFromCache = false;
        m_generationLastDispatched = false;
    }
    updateModePermissions();
}

void MainWindow::cancelGeneration()
{
    if (m_generationController->state() == GenerationController::State::Generating) {
        m_plan.reset();
        if (m_v2Mode && !m_reviewRegenerating) {
            m_v2ActiveGeneration.reset();
            updateV2BlueprintWatcher();
        }
        m_generationProgressDismissed = false;
        m_generationController->cancel();
    } else if (m_plan) {
        // Nothing is in flight. Keep an open review; only stop the remaining queue.
        if (m_reviewDialog) {
            stopFollowingGeneration();
            return;
        }
        m_plan.reset();
        if (m_v2Mode && !m_reviewRegenerating) {
            m_v2ActiveGeneration.reset();
            updateV2BlueprintWatcher();
        }
        m_generationUiPhase = GenerationController::Phase::Cancelled;
        m_generationProgressDetail = tr("Generation cancelled.");
        m_generationProgressDismissed = false;
    }
    updateGenerationUi();
}

void MainWindow::stopFollowingGeneration()
{
    if (!m_plan || m_plan->remaining.size() < 2)
        return;
    const auto current = m_plan->remaining.first();
    if (m_generationController->state() == GenerationController::State::Generating) {
        m_plan->remaining = {current};
        m_plan->total = m_generationCompletedCount + 1;
        m_generationTotalCount = m_plan->total;
        if (m_retryContext) {
            m_retryContext->remainingNodeIds = {current.nodeId};
            m_retryContext->completedCount = qMin(m_plan->total, m_generationCompletedCount);
            m_retryContext->totalCount = m_plan->total;
            m_retryContext->wasPlan = false;
        }
        m_generationProgressDetail = tr("Further generation stopped. Current node continues.");
        if (m_v2View)
            m_v2View->setOperationStatus(m_generationProgressDetail);
        updateGenerationUi();
    } else if (m_reviewDialog) {
        // Keep only the current module: retry must never resume skipped nodes.
        m_plan.reset();
        m_generationTotalCount = qMax(1, m_generationCompletedCount + 1);
        if (m_retryContext) {
            m_retryContext->remainingNodeIds = {current.nodeId};
            m_retryContext->wasPlan = false;
            m_retryContext->completedCount = qMin(m_generationTotalCount, m_generationCompletedCount);
            m_retryContext->totalCount = m_generationTotalCount;
        }
        m_generationProgressDetail = tr("Further generation stopped. Accepted files were kept.");
        if (m_v2View)
            m_v2View->setOperationStatus(m_generationProgressDetail);
        updateGenerationUi();
    }
}

void MainWindow::retryLastGeneration()
{
    if (!m_retryContext || !m_v2Mode || isOfflineContext(m_workspacePathEdit->text()))
        return;
    if (!m_v2Operation.isEmpty() || m_v2Dialog || m_reviewDialog
        || m_generationController->state() == GenerationController::State::Generating
        || m_buildService->isRunning() || m_runtime->isRunning())
        return;
    const auto failRetry = [this](const QString &msg) {
        m_v2LastGenerationError = msg;
        m_generationUiPhase = GenerationController::Phase::Failed;
        m_generationProgressDetail = msg;
        m_generationProgressDismissed = false;
        statusBar()->showMessage(msg);
        if (m_v2View)
            m_v2View->setOperationStatus(msg);
        updateGenerationUi();
    };
    if (!isV2GenerationAvailable() || !m_v2CompileContext) {
        failRetry(tr("Cannot retry: blueprint is not ready for generation."));
        return;
    }
    if (!m_planAction->isEnabled()) {
        failRetry(tr("Cannot retry: finish the current operation first."));
        return;
    }
    const auto retry = *m_retryContext;
    if (retry.remainingNodeIds.isEmpty()) {
        m_retryContext.reset();
        return;
    }
    const QString workspace = m_workspacePathEdit->text();
    if (m_projectEpoch != retry.projectEpoch || m_v2DocumentEpoch != retry.documentEpoch
        || m_v2SemanticEpoch != retry.semanticEpoch
        || normalizedProjectDirectory(workspace) != normalizedProjectDirectory(retry.workspace)) {
        m_retryContext.reset();
        failRetry(tr("Cannot retry: the project or workspace context changed."));
        return;
    }
    const auto compiled = *m_v2CompileContext;
    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &diskError)) {
        invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
        return;
    }
    // Retry only the current (failed, rejected or cancelled) module. Always go through
    // the normal plan dialog so the current provider and charge notice are confirmed.
    const QString nodeId = retry.remainingNodeIds.first();
    QString workspaceError;
    IncrementalGeneration::PlannedUpdate transition;
    const auto workspaceReady = [&] {
        if (!ProjectPaths::ensureWorkspace(compiled.directory, workspace, &workspaceError)) return false;
        if (!validateWorkspacePath(workspace, true, compiled.directory, compiled.canonicalDirectory, &workspaceError)) return false;
        const QDir directory(workspace);
        if ((directory.isReadable()
             && directory.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
            || verifyV2GeneratedWorkspace(workspace, compiled.document, &workspaceError)) return true;
        QString detail;
        transition = IncrementalGeneration::plan(workspace, compiled.document, &detail);
        if (!transition && !detail.isEmpty()) workspaceError = detail;
        return bool(transition);
    };
    if (!workspaceReady()) {
        failRetry(tr("Cannot retry: %1").arg(workspaceError));
        return;
    }
    const QString identity = v2ReviewSourceIdentity(compiled.sourceSha256, compiled.documentSha256,
                                                    compiled.coreIrSha256, compiled.unitIrSha256);
    const auto settings = AiProviderSettings::load(QSettings());
    if (!settings.validate()) {
        failRetry(tr("AI provider settings are invalid."));
        return;
    }
    const auto &retryDocument = compiled.document;
    const auto target = std::find_if(retryDocument.nodes.cbegin(), retryDocument.nodes.cend(),
                                     [&nodeId](const BlueprintNode &node) { return node.id == nodeId; });
    if (target == retryDocument.nodes.cend()) {
        failRetry(tr("Cannot retry: the selected module is no longer in the Blueprint."));
        return;
    }
    // Limit the selection, not the snapshot used to show the module's interfaces.
    GenerationPlanDialog dialog(retryDocument, workspace, identity, settings, this, transition, nodeId);
    auto *onlyButton = dialog.findChild<QPushButton *>(QStringLiteral("generationOnlySelected"));
    if (!onlyButton || !onlyButton->isEnabled()) {
        failRetry(tr("Cannot retry: this module is awaiting review or changed. Open the generation plan."));
        return;
    }
    if (dialog.exec() != QDialog::Accepted || !isV2GenerationAvailable() || !m_v2CompileContext
        || compiled.projectEpoch != m_projectEpoch || compiled.documentEpoch != m_v2DocumentEpoch
        || compiled.semanticEpoch != m_v2SemanticEpoch || workspace != m_workspacePathEdit->text()
        || !m_planAction->isEnabled()) {
        return;
    }
    if (!dialog.resumeNode().isEmpty()) {
        resumeReview(dialog.resumeNode(), /*example=*/false, settings);
        return;
    }
    if (m_workspaceBrowser->hasUnsavedChanges()) {
        failRetry(tr("Save your workspace edits before generating modules."));
        return;
    }
    if (transition && dialog.contractsOnly()) {
        invalidateBuild();
        QString error;
        if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &error)
            || !validateWorkspacePath(workspace, true, compiled.directory, compiled.canonicalDirectory, &error)
            || (m_beforeWorkspaceChange
                && (!m_beforeWorkspaceChange(workspace, tr("Before updating the project files"), &error)
                    || !verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText,
                                                       compiled.sourceSha256, &error)))
            || !transition->applyContracts(workspace, &error)) {
            failRetry(error);
            return;
        }
        rememberValidWorkspace(workspace);
        m_retryContext.reset();
        m_generationUiPhase = GenerationController::Phase::Idle;
        m_generationProgressDetail.clear();
        invalidateWorkspaceGuidanceCache();
        updateGenerationUi();
        m_v2View->setOperationStatus(tr("Local project ready to build. No AI requests were sent."));
        return;
    }
    QVector<GenerationPlanDialog::Request> requests;
    for (const auto &selected : dialog.selectedNodes()) {
        if (selected.nodeId == nodeId)
            requests.append(selected);
    }
    if (requests.isEmpty())
        return;
    m_generationProgressDismissed = false;
    m_generationCompletedCount = retry.completedCount;
    m_generationTotalCount = retry.completedCount + int(requests.size());
    m_generationActiveModel = settings.model;
    m_generationActiveOrigin = settings.displayOrigin();
    m_generationProgressDetail.clear();
    if (m_workbench->mode() != P2GWorkbench::Mode::Blueprint) m_reviewsInWorkbench = true;
    m_plan = GenerationPlan{requests, workspace, identity, settings, m_projectEpoch,
                            m_v2DocumentEpoch, m_v2SemanticEpoch, m_generationTotalCount};
    advanceGenerationPlan();
}

void MainWindow::updateV2BlueprintWatcher()
{
    clearV2BlueprintWatcher();
    if (!m_v2Mode || !m_v2BlueprintWatcher || (!m_v2ActiveGeneration && !m_v2ReviewContext)
        || m_v2Directory.isEmpty()) {
        return;
    }
    const QString filePath = QDir(m_v2Directory).filePath(QStringLiteral("blueprint.json"));
    if (QFileInfo::exists(m_v2Directory)) {
        m_v2BlueprintWatcher->addPath(m_v2Directory);
    }
    if (QFileInfo::exists(filePath)) {
        m_v2BlueprintWatcher->addPath(filePath);
    }
}

void MainWindow::clearV2BlueprintWatcher()
{
    if (!m_v2BlueprintWatcher)
        return;
    const QStringList files = m_v2BlueprintWatcher->files();
    if (!files.isEmpty())
        m_v2BlueprintWatcher->removePaths(files);
    const QStringList dirs = m_v2BlueprintWatcher->directories();
    if (!dirs.isEmpty())
        m_v2BlueprintWatcher->removePaths(dirs);
}

void MainWindow::onV2BlueprintDiskChanged()
{
    if (!m_v2Mode || (!m_v2ActiveGeneration && !m_v2ReviewContext)) {
        clearV2BlueprintWatcher();
        return;
    }
    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(m_v2Directory, m_v2BaselineSourceText, m_v2BaselineSha256, &diskError)) {
        invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
    }
}

bool MainWindow::verifyV2SessionContext(const V2GenerationSession &session, QString *error, bool invalidateOnFailure)
{
    QString reason;
    const bool stateMatches = m_v2Mode
        && m_projectEpoch == session.projectEpoch
        && m_v2DocumentEpoch == session.documentEpoch
        && m_v2SemanticEpoch == session.semanticEpoch
        && m_v2Directory == session.directory
        && m_v2BaselineSourceText == session.sourceText
        && m_v2BaselineSha256 == session.sourceSha256
        && m_v2Registry == session.registry
        && m_v2CompileContext.has_value()
        && m_v2CompileContext->documentSha256 == session.documentSha256
        && m_v2CompileContext->coreIrSha256 == session.coreIrSha256
        && m_v2CompileContext->unitIrSha256 == session.unitIrSha256
        && m_v2CompileContext->targetIR == session.targetIR
        && !isV2SemanticModified()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty()
        && !m_v2Dialog
        && normalizedProjectDirectory(m_workspacePathEdit->text()) == session.workspace;
    if (!stateMatches) {
        reason = tr("The Blueprint context changed. Acceptance is disabled.");
    } else if (!verifyV2DiskBlueprintUnchanged(session.directory, session.sourceText, session.sourceSha256, &reason)) {
    } else if (!validateWorkspacePath(session.workspace, /*mustExist=*/true, session.directory, session.canonicalDirectory, &reason)) {
    }
    if (!reason.isEmpty()) {
        if (error) *error = reason;
        if (invalidateOnFailure) {
            ++m_v2SemanticEpoch;
            cancelV2Compile();
            m_v2CompileContext.reset();
            if (m_v2Uncertain) {
                m_v2CompileState = V2CompileState::Uncertain;
                m_v2CompileError.clear();
                m_v2CompileErrorCode.clear();
            } else if (isV2SemanticModified()) {
                m_v2CompileState = V2CompileState::UnsavedDraft;
                m_v2CompileError.clear();
                m_v2CompileErrorCode.clear();
            } else {
                m_v2CompileState = V2CompileState::Failed;
                m_v2CompileError = reason;
                m_v2CompileErrorCode.clear();
            }
            m_v2ActiveGeneration.reset();
            m_v2ReviewContext.reset();
            clearV2BlueprintWatcher();
            m_v2LastGenerationError = reason;
            statusBar()->showMessage(reason);
            if (m_v2View) m_v2View->setOperationStatus(reason);
            updateModePermissions();
        }
        return false;
    }
    return true;
}

namespace {
enum class ReviewCloseOutcome { Unknown, Pending, Accepted, Rejected };

ReviewCloseOutcome inspectReviewOutcome(const QString &workspace, const QString &nodeId,
                                        const QString &identity, const QString &sessionId)
{
    if (workspace.isEmpty() || nodeId.isEmpty() || sessionId.isEmpty())
        return ReviewCloseOutcome::Unknown;
    if (GenerationPlanDialog::accepted(workspace, nodeId, identity, sessionId))
        return ReviewCloseOutcome::Accepted;
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr))
        return ReviewCloseOutcome::Unknown;
    const auto inspection = ReviewStore::inspectInitial(workspace, nodeId, manifest, nullptr);
    if (!inspection.session || inspection.session->id != sessionId
        || inspection.session->versions.isEmpty())
        return ReviewCloseOutcome::Unknown;
    const auto &version = inspection.session->versions.last();
    const auto batch = manifest.value(QStringLiteral("batches")).toObject()
                           .value(version.generationId).toObject();
    const auto files = batch.value(QStringLiteral("files")).toObject();
    const bool cancelled = batch.value(QStringLiteral("state")).toString() == QStringLiteral("cancelled");
    bool hasPending = false;
    bool hasRejected = false;
    for (const auto &file : version.files) {
        const QString state = files.value(file.relativePath).toObject()
                                  .value(QStringLiteral("state")).toString();
        if (state == QStringLiteral("pending"))
            hasPending = true;
        else if (state == QStringLiteral("rejected"))
            hasRejected = true;
    }
    if (hasPending && !cancelled)
        return ReviewCloseOutcome::Pending;
    if (cancelled || hasRejected)
        return ReviewCloseOutcome::Rejected;
    return ReviewCloseOutcome::Unknown;
}

enum class PendingReviewReuse { None, Reusable, Damaged };

// Reuse an existing pending review record instead of paying for a duplicate request.
// Every candidate byte is re-verified against the manifest and review digests.
PendingReviewReuse inspectPendingReviewReuse(const QString &workspace, const QString &nodeId,
                                             const QString &identity, QString *detail)
{
    if (detail) detail->clear();
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr))
        return PendingReviewReuse::None;
    const auto inspection = ReviewStore::inspectInitial(workspace, nodeId, manifest, nullptr);
    if (!inspection.session || inspection.session->versions.isEmpty())
        return PendingReviewReuse::None;
    const ReviewSession &session = *inspection.session;
    if (session.sourceIdentity != identity
        || session.blueprintSha256 != manifest.value(QStringLiteral("blueprintSha256")).toString())
        return PendingReviewReuse::None;
    const ReviewVersion &version = session.versions.constLast();
    const QJsonObject batch = manifest.value(QStringLiteral("batches")).toObject()
                                  .value(version.generationId).toObject();
    if (batch.value(QStringLiteral("nodeId")).toString() != nodeId
        || batch.value(QStringLiteral("state")).toString() != QStringLiteral("active"))
        return PendingReviewReuse::None;
    const QJsonObject records = batch.value(QStringLiteral("files")).toObject();
    bool hasPending = false;
    for (const ReviewFile &file : version.files) {
        const QJsonObject record = records.value(file.relativePath).toObject();
        if (record.value(QStringLiteral("state")).toString() != QStringLiteral("pending"))
            continue;
        hasPending = true;
        const QString digest = record.value(QStringLiteral("sha256")).toString();
        std::optional<QByteArray> bytes;
        if (digest.isEmpty() || digest != file.candidateSha256
            || !WorkspaceIo::read(workspace,
                                  QStringLiteral("candidates/") + version.generationId + '/'
                                      + nodeId + '/' + file.relativePath,
                                  bytes, nullptr)
            || !bytes || WorkspaceIo::sha256(*bytes) != digest) {
            if (detail) *detail = file.relativePath;
            return PendingReviewReuse::Damaged;
        }
    }
    return hasPending ? PendingReviewReuse::Reusable : PendingReviewReuse::None;
}

bool hasIncrementalUpdateHistory(const BlueprintDocument &document,
                                 const IncrementalGeneration::PlannedUpdate &update)
{
    if (!update)
        return false;
    if (!update->previewManifest().value(QStringLiteral("batches")).toObject().isEmpty())
        return true;
    const bool hasAiModules = std::any_of(document.nodes.cbegin(), document.nodes.cend(), [](const auto &node) {
        return node.type == NodeType::LogicModule || node.type == NodeType::UiPage;
    });
    return !hasAiModules && update->contractsOnlyAvailable();
}

void reconcileIncrementalWorkspaceInspection(const QString &workspace,
                                             const BlueprintDocument &document,
                                             const QString &sourceIdentity,
                                             bool offline,
                                             WorkflowGuidance::WorkspaceInspection &inspection,
                                             bool *incrementalUpdateAvailable,
                                             bool *contractsOnlyAvailable)
{
    if (incrementalUpdateAvailable) *incrementalUpdateAvailable = false;
    if (contractsOnlyAvailable) *contractsOnlyAvailable = false;
    if (offline)
        return;

    if (inspection.kind == WorkflowGuidance::WorkspaceKind::WrongWorkspace && inspection.earlierBlueprint) {
        const auto update = IncrementalGeneration::plan(workspace, document, nullptr);
        if (hasIncrementalUpdateHistory(document, update)) {
            if (incrementalUpdateAvailable) *incrementalUpdateAvailable = true;
            if (contractsOnlyAvailable) *contractsOnlyAvailable = update->contractsOnlyAvailable();
        }
        return;
    }

    if (inspection.blockedModules <= 0)
        return;
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, nullptr)
        || !verifyV2GeneratedWorkspace(workspace, document, nullptr))
        return;

    QVector<QString> moduleIds;
    for (const auto &node : document.nodes) {
        if (node.type == NodeType::LogicModule || node.type == NodeType::UiPage)
            moduleIds.append(node.id);
    }
    if (moduleIds.isEmpty())
        return;

    WorkflowGuidance::WorkspaceInspection reconciled;
    reconciled.totalModules = int(moduleIds.size());
    bool anyCarriedOver = false;
    for (const QString &nodeId : moduleIds) {
        QString reviewError;
        const auto reviewInfo = ReviewStore::inspectInitial(workspace, nodeId, manifest, &reviewError);
        auto decision = !reviewError.isEmpty()
            ? WorkflowGuidance::detail::ModuleDecision::Invalid
            : WorkflowGuidance::detail::evaluateModuleDecision(
                  workspace, nodeId, sourceIdentity, manifest, reviewInfo.session);
        bool carriedAffected = false;
        if (decision == WorkflowGuidance::detail::ModuleDecision::Invalid && reviewError.isEmpty()
            && reviewInfo.session
            && reviewInfo.session->blueprintSha256 != manifest.value(QStringLiteral("blueprintSha256")).toString()) {
            if (const auto earlier = IncrementalGeneration::previousFields(
                    workspace, manifest, nodeId, reviewInfo.session->blueprintSha256,
                    reviewInfo.revision.generationId)) {
                QJsonObject carriedManifest = manifest;
                carriedManifest[QStringLiteral("blueprintSha256")] = reviewInfo.session->blueprintSha256;
                decision = WorkflowGuidance::detail::evaluateModuleDecision(
                    workspace, nodeId, reviewInfo.session->sourceIdentity,
                    carriedManifest, reviewInfo.session);
                if (decision != WorkflowGuidance::detail::ModuleDecision::Invalid) {
                    anyCarriedOver = true;
                    carriedAffected = IncrementalGeneration::compare(
                        document, {{nodeId, *earlier}}).value(nodeId).affected();
                }
            }
        }
        const bool initialBlocked = reviewInfo.status == ReviewStore::InitialStatus::HistoryFull
            || reviewInfo.status == ReviewStore::InitialStatus::PendingBatch
            || reviewInfo.status == ReviewStore::InitialStatus::Invalid;
        const auto recordBlocked = [&] {
            ++reconciled.blockedModules;
            if (reconciled.firstBlockedNodeId.isEmpty())
                reconciled.firstBlockedNodeId = nodeId;
            if (reconciled.blockedReason.isEmpty()) {
                reconciled.blockedReason = reviewInfo.status == ReviewStore::InitialStatus::HistoryFull
                    ? MainWindow::tr("Review history full. Use a new workspace.")
                    : reviewInfo.status == ReviewStore::InitialStatus::PendingBatch
                        ? MainWindow::tr("Candidate missing its review. Keep this workspace and use a new one.")
                        : MainWindow::tr("Review unavailable or outdated");
            }
        };
        switch (decision) {
        case WorkflowGuidance::detail::ModuleDecision::Pending:
            ++reconciled.pendingModules;
            if (reconciled.firstPendingNodeId.isEmpty())
                reconciled.firstPendingNodeId = nodeId;
            break;
        case WorkflowGuidance::detail::ModuleDecision::Accepted:
            if (carriedAffected) {
                if (initialBlocked) recordBlocked();
                else ++reconciled.remainingModules;
            } else {
                ++reconciled.acceptedModules;
            }
            break;
        case WorkflowGuidance::detail::ModuleDecision::Rejected:
            if (initialBlocked) {
                recordBlocked();
            } else {
                ++reconciled.rejectedModules;
                ++reconciled.remainingModules;
            }
            break;
        case WorkflowGuidance::detail::ModuleDecision::New:
            if (initialBlocked) recordBlocked();
            else ++reconciled.remainingModules;
            break;
        case WorkflowGuidance::detail::ModuleDecision::Invalid:
            recordBlocked();
            break;
        }
    }
    if (!anyCarriedOver)
        return;

    if (reconciled.pendingModules > 0) {
        reconciled.kind = WorkflowGuidance::WorkspaceKind::PendingReview;
        reconciled.userDetail = MainWindow::tr("%1 module(s) awaiting local review.").arg(reconciled.pendingModules);
        reconciled.technicalDetail = QStringLiteral("REVIEW_PENDING: %1 pending, %2 accepted, %3 total")
            .arg(reconciled.pendingModules).arg(reconciled.acceptedModules).arg(reconciled.totalModules);
    } else if (reconciled.acceptedModules == reconciled.totalModules) {
        reconciled.kind = WorkflowGuidance::WorkspaceKind::ReadyToBuild;
        reconciled.userDetail = MainWindow::tr("All %1 module(s) are accepted and ready to build.")
            .arg(reconciled.totalModules);
    } else if (reconciled.blockedModules > 0) {
        reconciled.kind = WorkflowGuidance::WorkspaceKind::ReviewBlocked;
        reconciled.userDetail = reconciled.blockedReason.isEmpty()
            ? MainWindow::tr("This workspace cannot generate the remaining module(s).")
            : reconciled.blockedReason;
        reconciled.technicalDetail = QStringLiteral("REVIEW_BLOCKED: %1 blocked, %2 accepted, %3 rejected, %4 remaining")
            .arg(reconciled.blockedModules).arg(reconciled.acceptedModules)
            .arg(reconciled.rejectedModules).arg(reconciled.remainingModules);
    } else {
        reconciled.kind = WorkflowGuidance::WorkspaceKind::IncompleteModules;
        if (reconciled.rejectedModules > 0) {
            reconciled.userDetail = MainWindow::tr("%1/%2 modules accepted; %3 rejected or remaining.")
                .arg(reconciled.acceptedModules).arg(reconciled.totalModules).arg(reconciled.remainingModules);
            reconciled.technicalDetail = QStringLiteral("REVIEW_REJECTED: %1 accepted, %2 rejected, %3 remaining")
                .arg(reconciled.acceptedModules).arg(reconciled.rejectedModules).arg(reconciled.remainingModules);
        } else {
            reconciled.userDetail = MainWindow::tr("%1/%2 modules accepted; %3 remaining to generate.")
                .arg(reconciled.acceptedModules).arg(reconciled.totalModules).arg(reconciled.remainingModules);
        }
    }
    inspection = std::move(reconciled);
}
}

void MainWindow::showGenerationPlan(const QString &onlyNode)
{
    if (!m_planAction->isEnabled() || !isV2GenerationAvailable()) return;
    const auto compiled = *m_v2CompileContext;
    const auto workspace = m_workspacePathEdit->text();
    QString error;
    IncrementalGeneration::PlannedUpdate transition;
    QStringList removedIds;
    const auto workspaceReady = [&] {
        if (!ProjectPaths::ensureWorkspace(compiled.directory, workspace, &error)) return false;
        if (!validateWorkspacePath(workspace, true, compiled.directory, compiled.canonicalDirectory, &error)) return false;
        const QDir directory(workspace);
        if ((directory.isReadable()
             && directory.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
            || verifyV2GeneratedWorkspace(workspace, compiled.document, &error)) return true;
        QString detail;
        transition = IncrementalGeneration::plan(workspace, compiled.document, &detail, &removedIds);
        if (!transition && !detail.isEmpty()) error = detail;
        return bool(transition);
    };
    if (!workspaceReady()) {
        if (!removedIds.isEmpty()) {
            auto *warning = new QMessageBox(QMessageBox::Warning, GenerationPlanDialog::tr("Generation plan"),
                                            error, QMessageBox::Close, this);
            warning->setObjectName("generationPlanRemovedModules");
            warning->setTextFormat(Qt::PlainText);
            warning->setAttribute(Qt::WA_DeleteOnClose);
            warning->open();
        }
        m_v2View->setOperationStatus(tr("%1 Choose an empty workspace or use Prepare output folders.").arg(error));
        focusOutputField(m_workspacePathEdit);
        return;
    }
    const bool needsModules = std::any_of(compiled.document.nodes.cbegin(), compiled.document.nodes.cend(),
        [](const auto &node) { return node.type == NodeType::LogicModule || node.type == NodeType::UiPage; });
    if (!needsModules) {
        QMessageBox question(QMessageBox::Question, tr("Create local project"),
            tr("This blueprint needs no AI requests. Create the project files in %1?").arg(workspace),
            QMessageBox::Yes | QMessageBox::Cancel, this);
        question.setTextFormat(Qt::PlainText);
        question.setDefaultButton(QMessageBox::Cancel);
        if (question.exec() != QMessageBox::Yes || !m_planAction->isEnabled() || !isV2GenerationAvailable()
            || compiled.projectEpoch != m_projectEpoch || compiled.documentEpoch != m_v2DocumentEpoch
            || compiled.semanticEpoch != m_v2SemanticEpoch || workspace != m_workspacePathEdit->text())
            return;
        if (!snapshotProject(workspace, tr("Before generation"), &error)) {
            m_v2View->setOperationStatus(error);
            return;
        }
        invalidateBuild();
        if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &error)
            || !validateWorkspacePath(workspace, true, compiled.directory, compiled.canonicalDirectory, &error)
            || !(transition ? transition->applyContracts(workspace, &error)
                            : workspaceReady() && ProjectScaffolder::createRuntime(compiled.document, workspace, &error))) {
            invalidateWorkspaceGuidanceCache();
            updateGenerationUi();
            m_v2View->setOperationStatus(error);
            return;
        }
        rememberValidWorkspace(workspace);
        invalidateWorkspaceGuidanceCache();
        updateGenerationUi();
        m_v2View->setOperationStatus(tr("Local project ready to build. No AI requests were sent."));
        return;
    }
    const auto identity = v2ReviewSourceIdentity(compiled.sourceSha256, compiled.documentSha256,
                                                  compiled.coreIrSha256, compiled.unitIrSha256);
    const auto provider = AiProviderSettings::load(QSettings());
    GenerationPlanDialog dialog(compiled.document, workspace, identity, provider, this, transition);
    if (!onlyNode.isEmpty()) dialog.selectOnly(onlyNode);
    if (dialog.exec() != QDialog::Accepted || !isV2GenerationAvailable()
        || compiled.projectEpoch != m_projectEpoch || compiled.documentEpoch != m_v2DocumentEpoch
        || compiled.semanticEpoch != m_v2SemanticEpoch || workspace != m_workspacePathEdit->text()
        || !m_planAction->isEnabled()) return;
    if (!dialog.resumeNode().isEmpty()) {
        resumeReview(dialog.resumeNode(), /*example=*/false, provider);
        return;
    }
    if (m_workspaceBrowser->hasUnsavedChanges()) {
        m_v2View->setOperationStatus(tr("Save your workspace edits before generating modules."));
        return;
    }
    if (transition && dialog.contractsOnly()) {
        invalidateBuild();
        if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &error)
            || !validateWorkspacePath(workspace, true, compiled.directory, compiled.canonicalDirectory, &error)
            || (m_beforeWorkspaceChange
                && (!m_beforeWorkspaceChange(workspace, tr("Before updating the project files"), &error)
                    || !verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText,
                                                       compiled.sourceSha256, &error)))
            || !transition->applyContracts(workspace, &error)) {
            invalidateWorkspaceGuidanceCache();
            updateGenerationUi();
            m_v2View->setOperationStatus(error);
            return;
        }
        rememberValidWorkspace(workspace);
        invalidateWorkspaceGuidanceCache();
        updateGenerationUi();
        m_v2View->setOperationStatus(tr("Local project ready to build. No AI requests were sent."));
        return;
    }
    const auto nodes = dialog.selectedNodes();
    if (nodes.isEmpty()) return;
    // Keep the same review surface across all responses and retries, even
    // when returning to the canvas between modules in a generation plan.
    m_reviewsInWorkbench = m_workbench->mode() != P2GWorkbench::Mode::Blueprint;
    m_plan = GenerationPlan{nodes, workspace, identity, provider, m_projectEpoch, m_v2DocumentEpoch,
                            m_v2SemanticEpoch, int(nodes.size())};
    m_generationProgressDismissed = false;
    m_generationCompletedCount = 0;
    m_generationTotalCount = int(nodes.size());
    m_generationActiveModel = provider.model;
    m_generationActiveOrigin = provider.displayOrigin();
    m_generationProgressDetail.clear();
    QStringList remainingIds;
    remainingIds.reserve(nodes.size());
    for (const auto &req : nodes)
        remainingIds.append(req.nodeId);
    m_retryContext = RetryContext{remainingIds, workspace, identity, provider,
                                  m_projectEpoch, m_v2DocumentEpoch, m_v2SemanticEpoch,
                                  0, int(nodes.size()), true};
    advanceGenerationPlan();
}

void MainWindow::advanceGenerationPlan()
{
    if (!m_plan) return;
    const auto settings = AiProviderSettings::load(QSettings());
    const auto &plan = *m_plan;
    if (plan.remaining.isEmpty() || !isV2GenerationAvailable() || m_v2Dialog || m_reviewDialog
        || m_projectEpoch != plan.projectEpoch || m_v2DocumentEpoch != plan.documentEpoch
        || m_v2SemanticEpoch != plan.semanticEpoch || plan.workspace != m_workspacePathEdit->text()
        || !sameProvider(settings, plan.provider)
        || isBackgroundBuildBusy()) {
        // The previous request may have completed. No request was dispatched
        // for the next module, even if the provider changed between reviews.
        if (!plan.remaining.isEmpty()) m_generationNodeId = plan.remaining.first().nodeId;
        m_generationLastDispatched = false;
        m_generationLastFromCache = false;
        m_generationProgress->setState({});
        m_plan.reset();
        const QString msg = tr("Generation stopped. Check the project, workspace and model before continuing.");
        m_v2View->setOperationStatus(msg);
        m_generationUiPhase = GenerationController::Phase::Cancelled;
        m_generationProgressDetail = msg;
        updateGenerationUi();
        return;
    }
    // A provider may synchronously fail and clear the queue.
    const auto id = plan.remaining.first().nodeId;
    generateNode(id);
    if (m_plan && !m_reviewDialog && !m_v2ActiveGeneration) {
        m_plan.reset();
        updateGenerationUi();
    }
}

void MainWindow::finishPlannedReview(const QString &nodeId, const QString &sessionId)
{
    if (!m_plan || m_plan->remaining.isEmpty() || m_plan->remaining.first().nodeId != nodeId) return;
    const auto outcome = inspectReviewOutcome(m_plan->workspace, nodeId, m_plan->sourceIdentity, sessionId);
    if (!m_plan->currentReviewAccepted
        || !GenerationPlanDialog::accepted(m_plan->workspace, nodeId, m_plan->sourceIdentity, sessionId)) {
        QStringList remainingIds;
        remainingIds.reserve(m_plan->remaining.size());
        for (const auto &req : m_plan->remaining)
            remainingIds.append(req.nodeId);
        m_retryContext = RetryContext{remainingIds, m_plan->workspace, m_plan->sourceIdentity,
                                      m_plan->provider, m_plan->projectEpoch, m_plan->documentEpoch,
                                      m_plan->semanticEpoch, m_generationCompletedCount, m_plan->total, true};
        m_plan.reset();
        m_v2View->setOperationStatus(tr("Queue stopped. Open the generation plan to check remaining modules and reviews."));
        if (outcome == ReviewCloseOutcome::Pending) {
            m_generationUiPhase = GenerationController::Phase::Reviewing;
            m_generationProgressDetail = tr("Review paused with pending files. Resume review to continue.");
        } else if (outcome == ReviewCloseOutcome::Rejected) {
            m_generationUiPhase = GenerationController::Phase::Rejected;
            m_generationProgressDetail = tr("Candidate rejected for %1. You can retry generation.").arg(nodeId);
        } else {
            m_generationUiPhase = GenerationController::Phase::Reviewing;
            m_generationProgressDetail = tr("Queue stopped. Open the generation plan to check remaining modules and reviews.");
        }
        return;
    }
    m_plan->currentReviewAccepted = false;
    m_plan->remaining.removeFirst();
    m_generationCompletedCount = m_plan->total - int(m_plan->remaining.size());
    m_generationTotalCount = m_plan->total;
    if (m_plan->remaining.isEmpty()) {
        m_plan.reset();
        m_retryContext.reset();
        m_generationUiPhase = GenerationController::Phase::Completed;
        m_generationProgressDetail = tr("Selected modules accepted. Check any remaining modules before building.");
        m_v2View->setOperationStatus(m_generationProgressDetail);
    } else {
        QStringList remainingIds;
        remainingIds.reserve(m_plan->remaining.size());
        for (const auto &req : m_plan->remaining)
            remainingIds.append(req.nodeId);
        m_retryContext = RetryContext{remainingIds, m_plan->workspace, m_plan->sourceIdentity,
                                      m_plan->provider, m_plan->projectEpoch, m_plan->documentEpoch,
                                      m_plan->semanticEpoch, m_generationCompletedCount, m_plan->total, true};
        m_generationUiPhase = GenerationController::Phase::Accepted;
        m_generationProgressDetail = tr("Module %1 accepted. Continuing with next module.").arg(nodeId);
        // Leave the previous modal dialog's destruction stack before showing another.
        QTimer::singleShot(0, this, [this] { advanceGenerationPlan(); });
    }
}

void MainWindow::startGeneration()
{
    if (!m_v2Mode || !m_generateAction->isEnabled() || m_plan)
        return;
    m_reviewsInWorkbench = m_workbench->mode() != P2GWorkbench::Mode::Blueprint;
    generateNode(selectedV2NodeId());
}

void MainWindow::failGenerationPreflight(const QString &nodeId, const QString &message, bool clearCompiledPlan)
{
    // Local checks did not dispatch a request or open a cached review. Only
    // a confirmed plan can carry its queue and retry target into this attempt.
    m_generationNodeId = nodeId;
    m_generationLastFromCache = false;
    m_generationLastDispatched = false;
    m_generationCompletedCount = m_plan ? m_plan->total - int(m_plan->remaining.size()) : 0;
    m_generationTotalCount = m_plan ? m_plan->total : 1;
    if (!m_plan) {
        m_retryContext.reset();
        m_generationActiveModel.clear();
        m_generationActiveOrigin.clear();
    }
    m_generationProgress->setState({}); // Clear the previous request's elapsed time and transfer trace.
    if (clearCompiledPlan) {
        invalidateV2GenerationContext(message, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
        return;
    }
    m_v2LastGenerationError = message;
    m_generationUiPhase = GenerationController::Phase::Failed;
    m_generationProgressDetail = GenerationController::sanitizeSafeText(message);
    m_generationProgressDismissed = false;
    statusBar()->showMessage(message);
    if (m_v2View) m_v2View->setOperationStatus(message);
    updateGenerationUi();
}

void MainWindow::generateNode(const QString &nodeId)
{
    if (!m_v2Mode || isOfflineContext(m_workspacePathEdit->text()))
        return;
    if (!m_v2Operation.isEmpty() || m_v2Dialog || m_reviewDialog || isBackgroundBuildBusy()
        || m_generationController->state() == GenerationController::State::Generating)
        return;
    if (m_v2Uncertain) {
        const QString message = tr("Save outcome unknown. Inspect the file and explicitly reload before generating.");
        failGenerationPreflight(nodeId, message);
        return;
    }
    if (isV2SemanticModified()) {
        const QString message = tr("Save Blueprint semantic changes before generating.");
        failGenerationPreflight(nodeId, message);
        return;
    }
    if (!canUseV2BuildExport()) {
        const QString message = m_v2CompileError.isEmpty()
            ? tr("Blueprint cannot generate until compilation succeeds.")
            : tr("Blueprint cannot generate: %1").arg(compileHint());
        failGenerationPreflight(nodeId, message);
        return;
    }
    const auto compiled = *m_v2CompileContext;
    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &diskError)) {
        failGenerationPreflight(nodeId, diskError, /*clearCompiledPlan=*/true);
        return;
    }
    if (nodeId.isEmpty())
        return;
    const QString workspace = m_workspacePathEdit->text();
    QString pathError;
    const bool validPath = ProjectPaths::ensureWorkspace(compiled.directory, workspace, &pathError)
        && validateWorkspacePath(workspace, /*mustExist=*/true, compiled.directory,
                                                compiled.canonicalDirectory, &pathError);
    const QString identity = v2ReviewSourceIdentity(compiled.sourceSha256, compiled.documentSha256,
                                                    compiled.coreIrSha256, compiled.unitIrSha256);
    if (validPath && !m_plan) {
        QJsonObject manifest;
        const bool hasManifest = WorkspaceIo::loadManifest(workspace, manifest, nullptr);
        const bool matchesCurrent = hasManifest && verifyV2GeneratedWorkspace(workspace, compiled.document, nullptr);
        if (matchesCurrent) {
            // Direct generation bypasses the plan dialog. Apply its accepted-file
            // checks here too, before the controller can dispatch a paid request.
            const auto inspection = ReviewStore::inspectInitial(workspace, nodeId, manifest, nullptr);
            if (inspection.session || !manifest.value("files").toObject().isEmpty()
                || !manifest.value("batches").toObject().isEmpty()) {
                auto decision = WorkflowGuidance::detail::evaluateModuleDecision(
                    workspace, nodeId, identity, manifest, inspection.session);
                bool carriedAffected = false;
                if (decision == WorkflowGuidance::detail::ModuleDecision::Invalid
                    && inspection.session
                    && inspection.session->blueprintSha256 != manifest.value("blueprintSha256").toString()) {
                    if (const auto earlier = IncrementalGeneration::previousFields(
                            workspace, manifest, nodeId, inspection.session->blueprintSha256,
                            inspection.revision.generationId)) {
                        QJsonObject carriedManifest = manifest;
                        carriedManifest[QStringLiteral("blueprintSha256")] = inspection.session->blueprintSha256;
                        decision = WorkflowGuidance::detail::evaluateModuleDecision(
                            workspace, nodeId, inspection.session->sourceIdentity,
                            carriedManifest, inspection.session);
                        carriedAffected = IncrementalGeneration::compare(
                            compiled.document, {{nodeId, *earlier}}).value(nodeId).affected();
                    }
                }
                if (decision == WorkflowGuidance::detail::ModuleDecision::Accepted) {
                    if (carriedAffected) {
                        showGenerationPlan(nodeId);
                        return;
                    }
                    m_v2LastGenerationError.clear();
                    invalidateWorkspaceGuidanceCache();
                    updateGenerationUi();
                    m_v2View->setOperationStatus(tr("Already accepted: %1. Build the existing source or open Generation plan for remaining modules. No AI request was sent.").arg(nodeId));
                    return;
                }
                if (decision == WorkflowGuidance::detail::ModuleDecision::Invalid) {
                    pathError = tr("Source or review records for %1 have changed. No AI request was sent. Keep your edits and use a new empty workspace, or restore a verified backup.").arg(nodeId);
                }
            }
            if (pathError.isEmpty() && (inspection.status == ReviewStore::InitialStatus::HistoryFull
                || inspection.status == ReviewStore::InitialStatus::PendingBatch))
                pathError = GenerationPlanDialog::initialRequestError(inspection.status);
        } else {
            // Only offer a transition here for a runtime workspace with previous
            // generation history. Bare or legacy scaffolds keep their diagnostics.
            QJsonObject previous;
            if (WorkspaceIo::loadManifestSnapshot(workspace, previous, nullptr)
                && previous.value("version") == 2 && !previous.value("batches").toObject().isEmpty()) {
                showGenerationPlan(nodeId);
                return;
            }
            // Leave invalid workspaces to the scaffold checks below. They can name
            // the exact untracked or modified file that prevented generation.
            const auto initial = ReviewStore::initialStatus(workspace, nodeId);
            if (initial == ReviewStore::InitialStatus::HistoryFull || initial == ReviewStore::InitialStatus::PendingBatch)
                pathError = GenerationPlanDialog::initialRequestError(initial);
        }
    }
    if (!validPath || !pathError.isEmpty()) {
        failGenerationPreflight(nodeId, pathError);
        return;
    }
    QString reuseDetail;
    const auto pendingReuse = inspectPendingReviewReuse(workspace, nodeId, identity, &reuseDetail);
    if (pendingReuse == PendingReviewReuse::Damaged) {
        const QString message = tr("Existing review record for %1 is incomplete (%2). Resume review or reject it before generating.")
                                    .arg(nodeId, reuseDetail);
        failGenerationPreflight(nodeId, message);
        return;
    }
    if (pendingReuse == PendingReviewReuse::Reusable) {
        // Only the plan dialog showed the provider. A direct cache hit must
        // still confirm the destination before sending review feedback.
        resumeReview(nodeId, /*example=*/false, m_plan ? std::optional{m_plan->provider} : std::nullopt);
        return;
    }
    const auto provider = m_plan ? m_plan->provider : AiProviderSettings::load(QSettings());
    if (!provider.validate()) {
        failGenerationPreflight(nodeId, tr("AI provider settings are invalid."));
        return;
    }
    // The menu and toolbar can outlive a change in another settings window.
    // Never direct a one-click request to a different endpoint or model.
    if (!m_plan && (!m_quickProvider || !sameProvider(provider, *m_quickProvider))) {
        showGenerationPlan(nodeId);
        return;
    }
    // Before the first generation only the blueprint belongs to this project.
    // Leave any untracked output to the existing scaffold diagnostics.
    QJsonObject manifest;
    const bool existing = QFileInfo::exists(QDir(workspace).filePath("generation-manifest.json"));
    const bool legacy = existing && WorkspaceIo::loadManifestSnapshot(workspace, manifest, nullptr)
        && manifest.value("version") == 1;
    if (!snapshotProject(existing && !legacy ? workspace : QString(), tr("Before generation"), &pathError)) {
        failGenerationPreflight(nodeId, pathError);
        return;
    }
    m_v2LastGenerationError.clear();
    m_v2View->setOperationStatus({});
    m_generationNodeId = nodeId;
    invalidateBuild();
    // Capture before startRuntime(): injected clients may complete synchronously.
    m_generationSnapshot = compiled.document;
    V2GenerationSession session;
    session.projectEpoch = compiled.projectEpoch;
    session.documentEpoch = compiled.documentEpoch;
    session.semanticEpoch = compiled.semanticEpoch;
    session.directory = compiled.directory;
    session.canonicalDirectory = compiled.canonicalDirectory;
    session.sourceText = compiled.sourceText;
    session.sourceSha256 = compiled.sourceSha256;
    session.registry = compiled.registry;
    session.targetIR = compiled.targetIR;
    session.documentSha256 = compiled.documentSha256;
    session.coreIrSha256 = compiled.coreIrSha256;
    session.unitIrSha256 = compiled.unitIrSha256;
    session.workspace = normalizedProjectDirectory(workspace);
    session.nodeId = nodeId;
    session.provider = provider;
    m_v2ActiveGeneration = session;
    updateV2BlueprintWatcher();

    m_generationProgressDismissed = false;
    m_generationActiveModel = session.provider.model;
    m_generationActiveOrigin = session.provider.displayOrigin();
    m_generationProgressDetail.clear();
    m_generationLastFromCache = false;
    if (m_plan) {
        m_generationTotalCount = m_plan->total;
        m_generationCompletedCount = m_plan->total - int(m_plan->remaining.size());
        QStringList remainingIds;
        remainingIds.reserve(m_plan->remaining.size());
        for (const auto &req : m_plan->remaining)
            remainingIds.append(req.nodeId);
        m_retryContext = RetryContext{remainingIds, workspace, m_plan->sourceIdentity,
                                      m_plan->provider, m_plan->projectEpoch, m_plan->documentEpoch,
                                      m_plan->semanticEpoch, m_generationCompletedCount, m_plan->total, true};
    } else {
        if (!m_retryContext || m_retryContext->remainingNodeIds != QStringList{nodeId}) {
            m_generationCompletedCount = 0;
            m_generationTotalCount = 1;
        }
        m_retryContext = RetryContext{QStringList{nodeId}, workspace, identity, session.provider,
                                      compiled.projectEpoch, compiled.documentEpoch, compiled.semanticEpoch,
                                      m_generationCompletedCount, m_generationTotalCount, false};
    }

    QPointer<MainWindow> owner(this);
    const auto planned = m_plan ? std::optional{m_plan->remaining.first()} : std::nullopt;
    auto contextGuard = [owner, session, planned](QString *error) -> bool {
        if (!owner) {
            if (error) *error = MainWindow::tr("The Blueprint window is no longer available.");
            return false;
        }
        if (!owner->verifyV2SessionContext(session, error, /*invalidateOnFailure=*/true)) return false;
        // Check the exact review displayed in the preview, before sending and
        // again before persisting. Another instance may have cancelled a retry.
        if (planned && (!owner->m_plan || !GenerationPlanDialog::canRequest(
                session.workspace, *planned, owner->m_plan->sourceIdentity))) {
            const auto reason = GenerationPlanDialog::tr("Review changed. Reopen the generation plan to confirm.");
            owner->m_v2View->setOperationStatus(reason);
            if (error) *error = reason;
            return false;
        }
        return true;
    };
    const bool started = m_generationController->startRuntime(
        m_generationSnapshot, m_generationNodeId, workspace, session.provider,
        std::move(contextGuard), planned ? planned->update : nullptr,
        v2ReviewSourceIdentity(session.sourceSha256, session.documentSha256,
                               session.coreIrSha256, session.unitIrSha256));
    if (!started) {
        m_plan.reset();
        m_v2ActiveGeneration.reset();
        updateV2BlueprintWatcher();
    }
    updateGenerationUi();
}

void MainWindow::openReviewDialog(const BlueprintDocument &snapshot,
                                  const QString &workspace,
                                  ProjectScaffolder::Mode mode,
                                  ReviewSession session,
                                  const V2GenerationSession &v2Session)
{
    QPointer<MainWindow> owner(this);

    invalidateBuild();
    CandidateReviewDialog::ReviewIntegration integration;
    const auto sessionId = session.id;
    integration.session = std::move(session);
    integration.beforeApply = [owner, workspace](QString *error) {
        return owner && owner->snapshotProject(workspace, MainWindow::tr("Before accepting code"), error);
    };
    // Resuming a review is independent of the queue. Keep the provider the
    // user saw even when the plan is stopped or an initial response was delayed.
    const auto confirmedProvider = v2Session.provider;
    integration.requireProviderConfirmation = v2Session.resumedWithoutPlan;
    integration.providerModel = confirmedProvider.model;
    integration.providerOrigin = confirmedProvider.displayOrigin();
    integration.regenerate = [owner, snapshot, workspace, mode, confirmedProvider](
                                 const ReviewSession &submitted, QString *error) -> bool {
        if (!owner || !owner->m_reviewDialog) {
            if (error) {
                *error = MainWindow::tr("The review dialog is no longer available.");
            }
            return false;
        }
        if (owner->m_reviewRegenerating
            || owner->m_generationController->state() == GenerationController::State::Generating) {
            if (error) {
                *error = MainWindow::tr("Another generation is already in progress.");
            }
            return false;
        }

        if (!owner->m_v2Mode || !owner->m_v2ReviewContext.has_value()
            || owner->isOfflineContext(workspace)
            || !owner->m_v2Operation.isEmpty() || owner->m_v2Dialog) {
            if (error) {
                *error = MainWindow::tr("The Blueprint context changed. Regeneration is disabled.");
            }
            owner->m_reviewDialog->invalidateContext();
            return false;
        }
        const auto activeReview = *owner->m_v2ReviewContext;
        if (!owner->verifyV2SessionContext(activeReview, error, /*invalidateOnFailure=*/true)) {
            if (owner && owner->m_reviewDialog) {
                owner->m_reviewDialog->invalidateContext();
            }
            return false;
        }
        auto contextGuard = [owner, activeReview](QString *guardError) -> bool {
            if (!owner) {
                if (guardError) {
                    *guardError = MainWindow::tr("The Blueprint window is no longer available.");
                }
                return false;
            }
            const bool ok = owner->verifyV2SessionContext(activeReview, guardError,
                                                          /*invalidateOnFailure=*/true);
            if (!ok && owner && owner->m_reviewDialog) {
                owner->m_reviewDialog->invalidateContext();
            }
            return ok;
        };

        const auto settings = AiProviderSettings::load(QSettings());
        if (!sameProvider(confirmedProvider, settings)) {
            owner->m_plan.reset();
            owner->updateGenerationUi();
            if (error) *error = MainWindow::tr("AI settings changed. Reopen the generation plan to confirm the provider.");
            return false;
        }
        if (!owner->snapshotProject(workspace, MainWindow::tr("Before regeneration"), error))
            return false;
        owner->m_reviewRegenerating = true;
        const bool started = owner->m_generationController->regenerate(
            snapshot, workspace, settings, mode,
            submitted, std::move(contextGuard));
        if (!owner) {
            return false;
        }
        if (!started) {
            if (owner->m_reviewRegenerating) {
                owner->m_reviewRegenerating = false;
                if (error && error->isEmpty()) {
                    const QString ctrlErr = owner->m_generationController->errorMessage();
                    *error = ctrlErr.isEmpty()
                        ? MainWindow::tr("Could not start regeneration.")
                        : ctrlErr;
                }
            }
            owner->updateGenerationUi();
            return false;
        }
        owner->updateGenerationUi();
        return true;
    };
    integration.cancelRegenerate = [owner]() {
        if (owner && owner->m_reviewRegenerating) {
            owner->cancelGeneration();
        }
    };
    // Bundled candidates are for local review only. Never submit a demo review
    // to an AI provider, even when credentials happen to be configured.
    const bool exampleReview = !integration.session.versions.isEmpty()
        && integration.session.versions.last().generationId == QStringLiteral("example_") + integration.session.nodeId;
    if (isOfflineContext(workspace) || exampleReview) {
        integration.regenerate = {};
        integration.allowComments = false;
    }

    m_v2ReviewContext = v2Session;
    const QString reviewIdentity = v2ReviewSourceIdentity(
        v2Session.sourceSha256, v2Session.documentSha256,
        v2Session.coreIrSha256, v2Session.unitIrSha256);
    if (!isOfflineContext(workspace) && !exampleReview) {
        m_generationProgressDismissed = false;
        m_generationUiPhase = GenerationController::Phase::Reviewing;
        m_generationNodeId = v2Session.nodeId;
        m_generationActiveModel = v2Session.provider.model;
        m_generationActiveOrigin = v2Session.provider.displayOrigin();
        // A standalone review owns its retry target, even after a different request was cancelled.
        // Only an active plan can carry progress and remaining modules across reviews.
        if (!m_plan) {
            m_generationTotalCount = 1;
            m_generationCompletedCount = 0;
            m_retryContext = RetryContext{QStringList{v2Session.nodeId}, workspace, reviewIdentity,
                                          v2Session.provider, v2Session.projectEpoch,
                                          v2Session.documentEpoch, v2Session.semanticEpoch, 0, 1, false};
        }
    }
    auto reviewGuard = [owner, activeV2 = v2Session](QString *error) -> bool {
        if (!owner) {
            if (error) {
                *error = MainWindow::tr("The Blueprint window is no longer available.");
            }
            return false;
        }
        return owner->verifyV2SessionContext(activeV2, error, /*invalidateOnFailure=*/true);
    };
    auto *dialog = new CandidateReviewDialog(snapshot, workspace, std::move(integration),
                                       this, mode, std::move(reviewGuard));
    updateV2BlueprintWatcher();

    m_reviewDialog = dialog;
    connect(dialog, &CandidateReviewDialog::stopFollowingGenerationRequested, this, [this, dialog] {
        if (dialog != m_reviewDialog) return;
        stopFollowingGeneration();
    });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    if (!m_homeVisible && m_reviewsInWorkbench) {
        dialog->prepareForWorkbench();
        connect(dialog, &CandidateReviewDialog::backToCanvasRequested, this, [this, dialog] {
            if (m_reviewDialog != dialog) return;
            m_workbench->setMode(P2GWorkbench::Mode::Blueprint);
            m_workbench->showReview(nullptr);
            m_projectActions->setEnabled(true);
            updateGenerationUi();
        });
    } else {
        dialog->setWindowModality(Qt::ApplicationModal);
    }
    connect(dialog, &CandidateReviewDialog::fileDecisionRecorded, this,
            [this, dialog, project = m_projectEpoch](const QString &path, bool accepted) {
        if (project == m_projectEpoch && m_reviewDialog == dialog)
            m_chat->recordReview(dialog->reviewNodeId(), path, accepted);
    });
    // Another window may have accepted the batch while this review was pending.
    // Only a completed local review can authorize the next request.
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (m_plan && m_reviewDialog == dialog)
            m_plan->currentReviewAccepted = dialog->canContinueGeneration();
    });
    connect(dialog, &QObject::destroyed, this,
            [this, nodeId = v2Session.nodeId, sessionId, exampleReview, workspace, reviewIdentity](QObject *object) {
        if (m_reviewDialog.isNull() || QPointer<QObject>(m_reviewDialog).data() == object) {
            // QWidget may emit destroyed before clearing QPointer. Callbacks can refresh the UI.
            m_reviewDialog.clear();
            m_projectActions->setEnabled(!m_homeVisible || !m_v2Mode);
            if (m_reviewRegenerating) {
                m_reviewRegenerating = false;
                m_generationController->cancel();
            }
            const bool hadReviewContext = m_v2ReviewContext.has_value();
            if (m_v2ReviewContext) {
                m_v2ReviewContext.reset();
                updateV2BlueprintWatcher();
                if (exampleReview) showExampleReviewProgress();
            }
            const bool wasPlanned = m_plan && !m_plan->remaining.isEmpty()
                && m_plan->remaining.first().nodeId == nodeId;
            if (wasPlanned) {
                finishPlannedReview(nodeId, sessionId);
            } else if (hadReviewContext && !exampleReview && !isOfflineContext(workspace)) {
                const auto outcome = inspectReviewOutcome(workspace, nodeId, reviewIdentity, sessionId);
                if (outcome == ReviewCloseOutcome::Accepted) {
                    m_generationTotalCount = qMax(1, m_generationTotalCount);
                    m_generationCompletedCount = qMin(m_generationTotalCount, m_generationCompletedCount + 1);
                    m_retryContext.reset();
                    m_generationLastFromCache = false;
                    m_generationUiPhase = m_generationCompletedCount >= m_generationTotalCount
                        ? GenerationController::Phase::Completed
                        : GenerationController::Phase::Accepted;
                    m_generationProgressDetail = tr("Candidate accepted for %1.").arg(nodeId);
                } else if (outcome == ReviewCloseOutcome::Rejected) {
                    m_generationLastFromCache = false;
                    m_generationUiPhase = GenerationController::Phase::Rejected;
                    m_generationProgressDetail = tr("Candidate rejected for %1. You can retry generation.").arg(nodeId);
                } else if (outcome == ReviewCloseOutcome::Pending) {
                    m_generationUiPhase = GenerationController::Phase::Reviewing;
                    m_generationProgressDetail = tr("Review paused with pending files. Resume review to continue.");
                }
            }
        }
        updateGenerationUi();
    });
    showWorkbenchReview();
    updateGenerationUi();
}

void MainWindow::resumeReview(const QString &requestedNode, bool example,
                              std::optional<AiProviderSettings> plannedProvider)
{
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog || m_reviewDialog || isBackgroundBuildBusy()
        || m_generationController->state() == GenerationController::State::Generating) {
        return;
    }
    const QString nodeId = requestedNode.isEmpty() ? selectedV2NodeId() : requestedNode;
    if (m_v2Uncertain) {
        failGenerationPreflight(nodeId, tr("Save outcome unknown. Inspect the file and explicitly reload before resuming review."));
        return;
    }
    if (isV2SemanticModified()) {
        failGenerationPreflight(nodeId, tr("Save Blueprint semantic changes before resuming review."));
        return;
    }
    if (!canUseV2BuildExport()) {
        const QString message = m_v2CompileError.isEmpty()
            ? tr("Blueprint cannot resume review until compilation succeeds.")
            : tr("Blueprint cannot resume review: %1").arg(compileHint());
        failGenerationPreflight(nodeId, message);
        return;
    }
    const auto compiled = *m_v2CompileContext;
    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText,
                                        compiled.sourceSha256, &diskError)) {
        failGenerationPreflight(nodeId, diskError, /*clearCompiledPlan=*/true);
        return;
    }
    if (nodeId.isEmpty() || (example &&
        (m_exampleWorkspace.isEmpty() || QDir(m_workspacePathEdit->text()) != QDir(m_exampleWorkspace)
         || !EditorExample::matchesSourceDigest(compiled.sourceSha256)))) {
        return;
    }
    const QString workspace = m_workspacePathEdit->text();
    QString pathError;
    if (!validateWorkspacePath(workspace, /*mustExist=*/true, compiled.directory,
                              compiled.canonicalDirectory, &pathError)) {
        failGenerationPreflight(nodeId, pathError);
        return;
    }
    QString workspaceError;
    if (!verifyV2GeneratedWorkspace(workspace, compiled.document, &workspaceError)) {
        failGenerationPreflight(nodeId, workspaceError);
        return;
    }
    QString loadError;
    auto loaded = ReviewStore::loadLatest(workspace, nodeId, &loadError);
    if (!loaded) {
        failGenerationPreflight(nodeId, loadError.isEmpty()
                   ? tr("No saved review found for the selected node in this workspace.")
                   : tr("Cannot open saved review: %1").arg(loadError));
        return;
    }
    const QString expectedIdentity = v2ReviewSourceIdentity(
        compiled.sourceSha256, compiled.documentSha256,
        compiled.coreIrSha256, compiled.unitIrSha256);
    if (loaded->versions.isEmpty() || loaded->sourceIdentity != expectedIdentity
        || (example && loaded->versions.last().generationId != QStringLiteral("example_") + nodeId)) {
        failGenerationPreflight(nodeId, tr("Saved review does not match the current Blueprint source."));
        return;
    }
    V2GenerationSession session;
    session.projectEpoch = compiled.projectEpoch;
    session.documentEpoch = compiled.documentEpoch;
    session.semanticEpoch = compiled.semanticEpoch;
    session.directory = compiled.directory;
    session.canonicalDirectory = compiled.canonicalDirectory;
    session.sourceText = compiled.sourceText;
    session.sourceSha256 = compiled.sourceSha256;
    session.registry = compiled.registry;
    session.targetIR = compiled.targetIR;
    session.documentSha256 = compiled.documentSha256;
    session.coreIrSha256 = compiled.coreIrSha256;
    session.unitIrSha256 = compiled.unitIrSha256;
    session.workspace = normalizedProjectDirectory(workspace);
    session.nodeId = nodeId;
    session.provider = plannedProvider ? *plannedProvider : AiProviderSettings::load(QSettings());
    session.resumedWithoutPlan = !plannedProvider;
    if (!m_plan) m_reviewsInWorkbench = m_workbench->mode() != P2GWorkbench::Mode::Blueprint;

    m_v2LastGenerationError.clear();
    if (!m_exampleWorkspace.isEmpty() && QDir(workspace) == QDir(m_exampleWorkspace)) {
        clearExampleReviewProgress();
    } else if (m_v2View) {
        m_v2View->setOperationStatus({});
    }
    m_generationNodeId = nodeId;
    m_generationSnapshot = compiled.document;
    m_generationProgressDetail = tr("Reused existing review record for %1 (no provider request sent).").arg(nodeId);
    m_generationLastFromCache = true;
    m_generationLastDispatched = false;
    openReviewDialog(m_generationSnapshot, workspace, ProjectScaffolder::Mode::LinearRuntime,
                     std::move(*loaded), session);
}

QString MainWindow::rememberedProjectWorkspaceKey() const
{
    if (!m_v2Mode || m_v2Directory.isEmpty())
        return {};
    const QString projectKey = ProjectPaths::directoryKey(m_v2Directory);
    if (projectKey.isEmpty())
        return {};
    return QStringLiteral("workflow/lastWorkspace/") + WorkspaceIo::sha256(projectKey.toUtf8());
}

void MainWindow::rememberValidWorkspace(const QString &workspace)
{
    if (workspace.trimmed().isEmpty())
        return;
    const QString key = rememberedProjectWorkspaceKey();
    if (key.isEmpty())
        return;
    const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(workspace));
    if (clean.isEmpty() || QDir::isRelativePath(clean))
        return;
    const auto ownerKey = workspaceOwnerKey(clean);
    QSettings settings;
    if (!ownerKey.isEmpty() && !m_offlineProject && !settings.contains(ownerKey))
        settings.setValue(ownerKey, ProjectPaths::directoryKey(m_v2Directory));
    const QString root = m_offlineProject ? QString() : ProjectPaths::managedRoot(m_v2Directory);
    const QString defaultPath = root.isEmpty()
        ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(QDir(root).filePath(QStringLiteral("workspace"))));
    if (!defaultPath.isEmpty() && clean.compare(defaultPath, Qt::CaseInsensitive) == 0)
        return;
    if (!m_exampleWorkspace.isEmpty()
        && clean.compare(QDir::cleanPath(QDir::fromNativeSeparators(m_exampleWorkspace)), Qt::CaseInsensitive) == 0)
        return;
    if (settings.value(key).toString() != clean) {
        settings.setValue(key, clean);
        settings.sync();
    }
}

QString MainWindow::expectedProjectWorkspace(bool *verified) const
{
    if (verified)
        *verified = false;
    if (!m_v2Mode)
        return {};
    const BlueprintDocument *document = m_v2CompileContext ? &m_v2CompileContext->document : nullptr;
    const auto matches = [this, document](const QString &path) {
        if (!document || path.isEmpty() || !QFileInfo(path).isDir())
            return false;
        if (WorkflowGuidance::workspaceMatchesBlueprintSnapshot(path, *document))
            return true;
        if (m_offlineProject)
            return false;
        return hasIncrementalUpdateHistory(*document, IncrementalGeneration::plan(path, *document, nullptr));
    };
    if (!m_exampleWorkspace.isEmpty()) {
        if (verified)
            *verified = matches(m_exampleWorkspace);
        return m_exampleWorkspace;
    }
    const QString root = ProjectPaths::managedRoot(m_v2Directory);
    const QString defaultPath = root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("workspace"));
    // Only a previously recorded custom workspace that still matches this
    // Blueprint is offered as the original workspace. Copied projects use a
    // different key and cannot inherit another project's generated code.
    const QString key = rememberedProjectWorkspaceKey();
    if (!key.isEmpty()) {
        const QString remembered = QDir::cleanPath(QDir::fromNativeSeparators(
            QSettings().value(key).toString()));
        if (!remembered.isEmpty() && QDir::isAbsolutePath(remembered)
            && normalizedProjectDirectory(remembered) != normalizedProjectDirectory(defaultPath)) {
            QString pathError;
            const QString canonical = m_v2CompileContext ? m_v2CompileContext->canonicalDirectory : QString();
            const bool safePath = validateWorkspacePath(remembered, /*mustExist=*/false, m_v2Directory,
                                                       canonical, &pathError);
            if (safePath && matches(remembered)) {
                if (verified)
                    *verified = true;
                return remembered;
            }
        }
    }
    if (!defaultPath.isEmpty()) {
        if (verified)
            *verified = document && validateWorkspacePath(defaultPath, true, m_v2Directory,
                m_v2CompileContext->canonicalDirectory, nullptr) && matches(defaultPath);
        return defaultPath;
    }
    return {};
}

void MainWindow::invalidateWorkspaceGuidanceCache()
{
    m_workspaceGuidanceCache.valid = false;
    m_workspaceGuidanceCache.key.clear();
    m_workspaceGuidanceCache.incrementalUpdateAvailable = false;
    m_workspaceGuidanceCache.contractsOnlyAvailable = false;
}

void MainWindow::restoreOriginalWorkspace()
{
    const QString expected = expectedProjectWorkspace();
    if (!m_v2Mode || expected.isEmpty() || !m_v2Operation.isEmpty()
        || isBackgroundBuildBusy()) {
        return;
    }
    m_workspacePathEdit->setText(expected);
    applyWorkspacePathEdit();
    if (normalizedProjectDirectory(m_workspacePathEdit->text()) == normalizedProjectDirectory(expected)) {
        m_v2LastGenerationError.clear();
        const QString message = tr("Restored original workspace: %1").arg(QDir::toNativeSeparators(expected));
        statusBar()->showMessage(message);
        if (m_v2View)
            m_v2View->setOperationStatus(message);
        if (!m_exampleWorkspace.isEmpty() && QDir(expected) == QDir(m_exampleWorkspace))
            showExampleReviewProgress();
    }
    invalidateWorkspaceGuidanceCache();
    updateGenerationUi();
}

void MainWindow::setNextStepDismissed(bool dismissed)
{
    m_nextStepDismissed = dismissed;
    QSettings().setValue(QStringLiteral("ui/nextStepDismissed"), dismissed);
    if (m_showNextStepAction) {
        const QSignalBlocker blocked(m_showNextStepAction);
        m_showNextStepAction->setChecked(!dismissed);
    }
    updateNextStepVisibility();
}

void MainWindow::updateNextStepVisibility()
{
    const bool hasGuidance = m_v2Mode && !m_homeVisible && m_nextStep && !m_nextStep->text().isEmpty();
    const bool visible = hasGuidance && !m_nextStepDismissed;
    if (m_nextStep)
        m_nextStep->setVisible(visible);
    if (m_dismissNextStepButton)
        m_dismissNextStepButton->setVisible(visible);
}

void MainWindow::invalidateGenerationContext()
{
    m_plan.reset();
    m_retryContext.reset();
    if (m_v2Mode) {
        m_v2LastGenerationError.clear();
        const QString currentWorkspace = normalizedProjectDirectory(m_workspacePathEdit->text());
        const bool activeMatches = !m_v2ActiveGeneration || m_v2ActiveGeneration->workspace == currentWorkspace;
        const bool reviewMatches = !m_v2ReviewContext || m_v2ReviewContext->workspace == currentWorkspace;
        if (!activeMatches || !reviewMatches) {
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/false, /*showFeedback=*/false);
            return;
        }
        updateGenerationUi();
    }
}

void MainWindow::updateGenerationUi()
{
    if (!m_generationController)
        return;
    const auto workspace = m_workspacePathEdit->text();
    // Selection changes refresh the UI frequently. Only cache the display
    // decision. Both AI entry points recheck the actual workspace on disk.
    if (m_v2Mode && !m_offlineProject && m_checkedWorkspace != workspace) {
        m_checkedWorkspace = workspace;
        m_offlineWorkspace = EditorExample::isOfflineDirectory(workspace);
    }
    const bool offline = m_v2Mode && (m_offlineProject || m_offlineWorkspace);
    const bool generating = m_generationController->state() == GenerationController::State::Generating;
    if (m_reviewDialog)
        m_reviewDialog->setFollowingGenerationPending(m_plan && m_plan->remaining.size() > 1);
    const bool idle = !generating && !m_plan && !m_reviewDialog && !m_v2Dialog
        && !isBackgroundBuildBusy();
    const bool canBuild = idle && (!m_v2Mode || canUseV2BuildExport()) && m_v2Operation.isEmpty();
    // A mounted review can be covered by the canvas. Keep its unsaved
    // comments attached to this project until the reviewer closes it.
    const bool canOpen = !m_reviewDialog && !m_v2Dialog && m_v2Operation.isEmpty() && !isBackgroundBuildBusy();
    m_newV2Action->setEnabled(canOpen);
    m_openV2Action->setEnabled(canOpen);
    m_recentMenu->setEnabled(canOpen);
    m_saveProjectAsAction->setEnabled(canOpen && m_v2Mode && m_v2Baseline["writable"].toBool() && !m_v2Uncertain);
    m_offlineExampleAction->setEnabled(canOpen && !m_plan);
    m_welcome->setExampleEnabled(m_offlineExampleAction->isEnabled());
    if (m_homeAction) m_homeAction->setEnabled(!m_homeVisible && idle && canOpen);
    m_toolbarBuildAction->setEnabled(canBuild);
    m_buildProjectButton->setEnabled(canBuild);
    if (m_buildAndRunProjectButton) m_buildAndRunProjectButton->setEnabled(canBuild && m_v2Mode);
    if (m_detectBuildEnvironmentButton)
        m_detectBuildEnvironmentButton->setEnabled(m_v2Operation.isEmpty() && !isBackgroundBuildBusy());
    if (m_deployProjectButton) {
        const bool deployedReady = canBuild && m_v2Mode && !m_runtime->executablePath().isEmpty()
            && m_runtime->trustedQtKit().has_value();
        m_deployProjectButton->setEnabled(deployedReady);
    }
    m_diagnoseBuild->setEnabled(canBuild);
    m_openProjectFolder->setEnabled(m_v2Mode);
    m_projectHistoryAction->setEnabled(m_v2Mode && idle && !offline && !m_v2Uncertain && m_v2Operation.isEmpty());
    m_copyProjectPath->setEnabled(m_v2Mode);
    m_exportProjectButton->setEnabled(canBuild);
    m_toolbarExportAction->setEnabled(canBuild);
    m_runAction->setEnabled(m_v2Mode && canBuild && !m_runtime->executablePath().isEmpty());
    m_runAction->setVisible(!m_runtime->isRunning());
    m_stopAction->setVisible(m_runtime->isRunning());
    m_aiSettingsAction->setEnabled(!offline && !m_plan && !generating && m_v2Operation.isEmpty());
    const bool suggest = idle && m_v2Mode && !m_v2Uncertain && m_v2Operation.isEmpty()
        && m_v2Baseline["writable"].toBool()
        && !singleV2UnitId(m_v2Accepted["readResult"].toObject()).isEmpty();
    m_suggestBlueprintAction->setEnabled(suggest);
    m_suggestBlueprintAction->setStatusTip(suggest
        ? tr("Preview a draft, connections or local edits. No key is needed for local preview.")
        : tr("Open a writable single-unit project and finish any pending operation first."));
    m_suggestBlueprintAction->setToolTip(m_suggestBlueprintAction->statusTip());
    m_planAction->setVisible(!offline);
    m_generateAction->setVisible(!offline);
    m_cancelGenerationAction->setVisible(!offline || generating || m_plan.has_value());
    m_planAction->setEnabled(!offline && idle && canUseV2BuildExport());
    m_prepareOutputAction->setEnabled(!m_offlineProject && idle && canUseV2BuildExport());
    m_checkAction->setEnabled(m_v2Mode && idle && m_v2Operation.isEmpty() && !m_v2Uncertain
        && (m_v2Baseline["writable"].toBool() || !isV2SemanticModified())
        && m_v2CompileState != V2CompileState::Compiling);
    const bool example = !m_exampleWorkspace.isEmpty() && QDir(workspace) == QDir(m_exampleWorkspace)
        && canUseV2BuildExport()
        && EditorExample::matchesSourceDigest(m_v2CompileContext->sourceSha256);
    if (!example) clearExampleReviewProgress();
    for (auto *action : {m_reviewCompute, m_reviewResult}) {
        action->setVisible(example);
        action->setEnabled(example && idle);
    }
    if (m_v2Mode) {
        const auto state = m_generationController->state();
        const bool busy = !m_v2Operation.isEmpty() || m_v2Dialog != nullptr;
        const bool compiledReady = canUseV2BuildExport();
        const bool writable = m_v2Baseline.value(QStringLiteral("writable")).toBool();
        const QString selectedId = compiledReady ? selectedV2NodeId() : QString();
        bool runtimeGeneratable = false;
        bool hasAiModules = false;
        if (compiledReady) {
            for (const auto &node : m_v2CompileContext->document.nodes) {
                const bool aiNode = node.type == NodeType::LogicModule || node.type == NodeType::UiPage;
                if (aiNode)
                    hasAiModules = true;
                if (!selectedId.isEmpty() && node.id == selectedId)
                    runtimeGeneratable = aiNode;
            }
        }
        // Workspace inspection hashes accepted files. Selection changes reuse a
        // cached hint keyed by the compiled Blueprint and workspace manifest;
        // path typing is debounced, and every write or workspace switch changes
        // the key (or clears the cache). Real actions re-check the disk.
        QString expectedWorkspace;
        bool restoreTargetVerified = false;
        bool incrementalUpdateAvailable = false;
        bool contractsOnlyAvailable = false;
        WorkflowGuidance::WorkspaceInspection workspaceInspection;
        if (compiledReady) {
            const QString identity = v2ReviewSourceIdentity(
                m_v2CompileContext->sourceSha256, m_v2CompileContext->documentSha256,
                m_v2CompileContext->coreIrSha256, m_v2CompileContext->unitIrSha256);
            const QFileInfo manifestInfo(QDir(workspace).filePath(QStringLiteral("generation-manifest.json")));
            const QString manifestSignature = manifestInfo.exists()
                ? QStringLiteral("%1:%2:%3").arg(manifestInfo.size())
                      .arg(manifestInfo.lastModified().toMSecsSinceEpoch()).arg(manifestInfo.isFile())
                : QStringLiteral("missing");
            const QFileInfo receiptInfo(QDir(workspace).filePath(QStringLiteral("incremental/module-baselines.json")));
            const QString receiptSignature = receiptInfo.exists()
                ? QStringLiteral("%1:%2:%3").arg(receiptInfo.size())
                      .arg(receiptInfo.lastModified().toMSecsSinceEpoch()).arg(receiptInfo.isFile())
                : QStringLiteral("missing");
            const QString cacheKey = QStringList{
                workspace, identity, m_v2Directory,
                writable ? QStringLiteral("w") : QStringLiteral("r"),
                offline ? QStringLiteral("offline") : QStringLiteral("online"),
                QString::number(m_projectEpoch), QString::number(m_v2DocumentEpoch),
                QString::number(m_v2SemanticEpoch), QString::number(int(state)),
                m_reviewDialog ? QStringLiteral("review") : QString(),
                m_plan ? QStringLiteral("plan") : QString(),
                manifestSignature, receiptSignature
            }.join(QLatin1Char('\n'));
            const bool cacheHit = m_workspaceGuidanceCache.valid && m_workspaceGuidanceCache.key == cacheKey;
            const bool editingWorkspace = m_workspacePathEdit
                && m_workspacePathEdit->hasFocus()
                && QApplication::focusWidget() == m_workspacePathEdit;
            const bool defer = !cacheHit && !m_guidanceInspectNow && editingWorkspace
                && m_workspaceGuidanceCache.valid;
            if (!cacheHit && !defer) {
                QString pathError;
                QString pathTechError;
                const bool pathValid = !workspace.trimmed().isEmpty()
                    && validateWorkspacePath(workspace, /*mustExist=*/false,
                                            m_v2CompileContext->directory,
                                            m_v2CompileContext->canonicalDirectory,
                                            &pathError, &pathTechError);
                auto inspection = WorkflowGuidance::inspectWorkspace(
                    workspace, m_v2CompileContext->document, identity,
                    pathValid, pathError, pathTechError);
                bool canIncrementallyUpdate = false;
                bool canUpdateContractsOnly = false;
                if (pathValid) {
                    reconcileIncrementalWorkspaceInspection(
                        workspace, m_v2CompileContext->document, identity, offline,
                        inspection, &canIncrementallyUpdate, &canUpdateContractsOnly);
                }
                const bool generatedForBlueprint = canIncrementallyUpdate
                    || inspection.kind == WorkflowGuidance::WorkspaceKind::PendingReview
                    || inspection.kind == WorkflowGuidance::WorkspaceKind::ReviewBlocked
                    || inspection.kind == WorkflowGuidance::WorkspaceKind::IncompleteModules
                    || inspection.kind == WorkflowGuidance::WorkspaceKind::ReadyToBuild;
                if (generatedForBlueprint)
                    rememberValidWorkspace(workspace);
                bool verifiedTarget = false;
                const QString target = expectedProjectWorkspace(&verifiedTarget);
                m_workspaceGuidanceCache.valid = true;
                m_workspaceGuidanceCache.key = cacheKey;
                m_workspaceGuidanceCache.inspection = inspection;
                m_workspaceGuidanceCache.restorePath = target;
                m_workspaceGuidanceCache.restoreVerified = verifiedTarget;
                m_workspaceGuidanceCache.incrementalUpdateAvailable = canIncrementallyUpdate;
                m_workspaceGuidanceCache.contractsOnlyAvailable = canUpdateContractsOnly;
            } else if (defer && m_guidanceDebounceTimer) {
                m_guidanceDebounceTimer->start();
            }
            workspaceInspection = m_workspaceGuidanceCache.inspection;
            expectedWorkspace = m_workspaceGuidanceCache.restorePath;
            restoreTargetVerified = m_workspaceGuidanceCache.restoreVerified;
            incrementalUpdateAvailable = m_workspaceGuidanceCache.incrementalUpdateAvailable;
            contractsOnlyAvailable = m_workspaceGuidanceCache.contractsOnlyAvailable;
        } else {
            expectedWorkspace = expectedProjectWorkspace();
            if (m_workspaceGuidanceCache.valid)
                invalidateWorkspaceGuidanceCache();
        }
        const bool canRestoreWorkspace = !expectedWorkspace.isEmpty()
            && normalizedProjectDirectory(workspace) != normalizedProjectDirectory(expectedWorkspace);
        if (m_restoreWorkspaceButton) {
            m_restoreWorkspaceButton->setVisible(canRestoreWorkspace);
            m_restoreWorkspaceButton->setEnabled(canRestoreWorkspace && idle && m_v2Operation.isEmpty());
        }
        const bool canStart = compiledReady && !busy && idle;
        m_generateAction->setEnabled(runtimeGeneratable && canStart && !offline);
        m_cancelGenerationAction->setEnabled(state == GenerationController::State::Generating || m_plan.has_value());
        const bool mountedReview = m_reviewDialog && !m_reviewDialog->isWindow();
        m_resumeReviewAction->setEnabled(mountedReview
            || (runtimeGeneratable && canStart && !m_workspacePathEdit->text().trimmed().isEmpty()));

        const QString hintText = !compiledReady ? compileHint() : QString();
        const bool checkFailed = m_v2CompileState == V2CompileState::Failed && !hintText.isEmpty();
        const QString runIssue = canBuild ? m_runtime->unavailableReason() : QString();

        WorkflowGuidance::Input guidanceInput;
        guidanceInput.v2Mode = true;
        guidanceInput.writable = writable;
        guidanceInput.readOnlyReason = m_v2Baseline.value(QStringLiteral("readOnlyReason")).toString();
        guidanceInput.offline = offline;
        guidanceInput.uncertain = m_v2Uncertain;
        guidanceInput.semanticModified = isV2SemanticModified();
        guidanceInput.compiling = m_v2CompileState == V2CompileState::Compiling;
        guidanceInput.compiledReady = compiledReady;
        guidanceInput.checkFailed = checkFailed;
        guidanceInput.compileHint = hintText;
        guidanceInput.compileTechnicalDetail = m_v2CompileError;
        guidanceInput.runtimeRunning = m_runtime->isRunning();
        guidanceInput.building = m_buildService->isRunning();
        guidanceInput.reviewing = m_reviewDialog != nullptr;
        guidanceInput.generating = generating;
        guidanceInput.hasPlan = m_plan.has_value();
        if (m_plan) {
            guidanceInput.planCurrent = m_plan->total - m_plan->remaining.size() + 1;
            guidanceInput.planTotal = m_plan->total;
            guidanceInput.planNodeId = m_plan->remaining.isEmpty() ? QString() : m_plan->remaining.first().nodeId;
        }
        guidanceInput.canBuild = canBuild;
        guidanceInput.canRun = m_runAction->isEnabled();
        guidanceInput.runUnavailableReason = runIssue;
        guidanceInput.requiresSingleConfigBuild = m_runtime->requiresSingleConfigBuild();
        guidanceInput.exported = !m_lastExportIdentity.isEmpty();
        guidanceInput.hasAiModules = hasAiModules;
        guidanceInput.runtimeGeneratableSelected = runtimeGeneratable;
        guidanceInput.canRestoreOriginalWorkspace = canRestoreWorkspace;
        guidanceInput.restoreTargetVerified = restoreTargetVerified;
        guidanceInput.workspacePath = workspace;
        guidanceInput.expectedWorkspacePath = expectedWorkspace;
        guidanceInput.lastGenerationError = m_v2LastGenerationError;
        if (compiledReady) {
            guidanceInput.workspace = workspaceInspection;
            guidanceInput.aiConfig = WorkflowGuidance::inspectAiConfig(offline, hasAiModules);
        }
        // Reuse the guidance inspection instead of rescanning review records per UI refresh.
        m_pendingReviewCount = compiledReady ? guidanceInput.workspace.pendingModules : 0;
        m_firstPendingNodeId = compiledReady ? guidanceInput.workspace.firstPendingNodeId : QString();
        m_firstPendingModel.clear();
        if (m_pendingReviewCount > 0 && !m_firstPendingNodeId.isEmpty() && m_v2CompileContext) {
            QJsonObject manifest;
            if (WorkspaceIo::loadManifest(workspace, manifest, nullptr)) {
                const auto inspection = ReviewStore::inspectInitial(workspace, m_firstPendingNodeId, manifest, nullptr);
                if (inspection.session && !inspection.session->versions.isEmpty()) {
                    m_firstPendingModel = manifest.value(QStringLiteral("batches")).toObject()
                        .value(inspection.session->versions.constLast().generationId).toObject()
                        .value(QStringLiteral("model")).toString();
                }
            }
        }

        const WorkflowGuidance::Result guidance = WorkflowGuidance::evaluate(guidanceInput);

        QString status = guidance.statusText;
        QString tooltip = guidance.statusTooltip;
        QString nextStepLabel = guidance.nextStepLabel;
        QString nextStepTooltip = guidance.nextStepTooltip;
        QString next = guidance.summaryNext;
        if (incrementalUpdateAvailable && guidance.phase == WorkflowGuidance::Phase::WorkspaceMismatch) {
            const QString baseStatus = contractsOnlyAvailable
                ? tr("Blueprint changed — project files can be updated")
                : tr("Blueprint changed — incremental update available");
            status = writable ? baseStatus : tr("Read-only · %1").arg(baseStatus);
            nextStepLabel = contractsOnlyAvailable
                ? tr("Open Generation plan to update project files (no AI request needed)")
                : tr("Open Generation plan to update affected modules");
            nextStepTooltip = contractsOnlyAvailable
                ? tr("No module interfaces or requirements changed. Open Generation plan to update project files locally while keeping your source files.")
                : tr("Open Generation plan to regenerate only affected modules while preserving unaffected source files and local edits.");
            if (!writable) {
                nextStepTooltip += QLatin1Char(' ')
                    + tr("Read-only project: copy or use Save As to edit; reviewing, building, and exporting remain available.");
            }
            tooltip = nextStepTooltip;
            next = nextStepLabel;
        }
        if (!m_runtime->isRunning() && !m_buildService->isRunning() && !m_v2Uncertain
            && !isV2SemanticModified() && m_v2CompileState != V2CompileState::Compiling && compiledReady) {
            if (!m_v2LastGenerationError.isEmpty() && state != GenerationController::State::Generating) {
                status = tr("Failed: %1").arg(m_v2LastGenerationError);
                tooltip = m_v2LastGenerationError;
            } else if (!offline && state == GenerationController::State::Failed
                       && m_generationUiPhase == GenerationController::Phase::Failed) {
                status = tr("Failed: %1").arg(m_generationController->errorMessage());
                if (!m_generationNodeId.isEmpty())
                    status = tr("%1: %2").arg(m_generationNodeId, status);
            } else if (!offline && state == GenerationController::State::Cancelled
                       && m_generationUiPhase == GenerationController::Phase::Cancelled) {
                status = tr("Cancelled");
                if (!m_generationNodeId.isEmpty())
                    status = tr("%1: %2").arg(m_generationNodeId, status);
            }
            // Success/Idle keep the workflow guidance status so review,
            // pending-review and accepted-module states stay distinguishable.
        }
        if (m_plan)
            status = tr("Queue %1/%2 · %3").arg(m_plan->total - m_plan->remaining.size() + 1)
                         .arg(m_plan->total).arg(m_plan->remaining.first().nodeId);
        if (m_failedBuild && canBuild && !m_runtime->isRunning() && !m_buildService->isRunning()
            && !m_reviewDialog && !generating && !m_v2Uncertain
            && m_v2CompileState != V2CompileState::Compiling && !m_runAction->isEnabled())
            next = tr("Diagnose the failure in Output settings");
        const auto project = m_v2Accepted["readResult"].toObject()["document"].toObject()
                                 ["projectName"].toString(QFileInfo(m_v2Directory).fileName());
        m_buildSummary->setText(tr("%1 · %2 · Next: %3").arg(project, status, next));
        m_buildSummary->setToolTip(m_buildSummary->text() + QLatin1Char('\n')
                                   + QDir::toNativeSeparators(m_v2Directory));
        // The message beside this label already names the repair. Keep room for both.
        m_nextStep->setText(tr("Next: %1").arg(nextStepLabel));
        m_nextStep->setToolTip(nextStepTooltip);
        updateNextStepVisibility();
        m_checkAction->setToolTip(m_checkAction->isEnabled() ? tr("Save and check the blueprint (F5)") : next);
        m_prepareOutputAction->setToolTip(m_offlineProject
            ? tr("The offline example uses its own output folders.")
            : m_prepareOutputAction->isEnabled() ? m_prepareOutputAction->text() : next);
        m_planAction->setToolTip(m_planAction->isEnabled() ? tr("Choose modules and confirm before generation") : next);
        if (m_generateAction->isEnabled()) {
            const auto provider = AiProviderSettings::load(QSettings());
            m_quickProvider = provider;
            m_generateAction->setToolTip(tr("Generate the selected module only") + QLatin1Char('\n')
                + tr("This shortcut can send a request without opening the generation plan.") + QLatin1Char('\n')
                + QStringList{selectedId, provider.model, provider.displayOrigin()}.join(QStringLiteral(" · "))
                + QLatin1Char('\n') + P2GContext::generationScope());
        } else {
            m_quickProvider.reset();
            m_generateAction->setToolTip(canStart ? tr("Select a logic module or page first") : next);
        }
        m_resumeReviewAction->setToolTip(mountedReview
            ? tr("Resume review for %1").arg(m_reviewDialog->reviewNodeId())
            : m_resumeReviewAction->isEnabled() ? tr("Resume review for the selected module")
            : canStart && !workspace.isEmpty() ? tr("Select a logic module or page first") : next);
        m_runAction->setToolTip(m_runAction->isEnabled() ? tr("Run the last successful build")
            : !runIssue.isEmpty() ? runIssue
            : canBuild ? tr("Build this project before running it") : next);
        for (auto *action : {m_toolbarBuildAction, m_toolbarExportAction})
            action->setToolTip(canBuild ? action->text() : next);
        m_buildProjectButton->setToolTip(m_toolbarBuildAction->toolTip());
        m_exportProjectButton->setToolTip(m_toolbarExportAction->toolTip());
        m_generationStatus->setText(status);
        m_generationStatus->setToolTip(tooltip);
        // The shared output strip already shows this exact status.
        m_generationStatus->setVisible(!m_outputPanel);
        updateGenerationProgressUi();
        return;
    }
    m_prepareOutputAction->setToolTip(tr("Open a project to prepare its output folders."));
    m_buildSummary->setText(tr("Open a project or choose a workspace in Advanced settings."));
    m_buildSummary->setToolTip(m_buildSummary->text());
    m_generationStatus->setToolTip({});
    m_generateAction->setEnabled(false);
    m_cancelGenerationAction->setEnabled(false);
    m_resumeReviewAction->setEnabled(false);
    m_nextStep->clear();
    updateNextStepVisibility();
    if (m_restoreWorkspaceButton)
        m_restoreWorkspaceButton->setVisible(false);
    m_generationStatus->clear();
    m_pendingReviewCount = 0;
    m_firstPendingNodeId.clear();
    m_firstPendingModel.clear();
    updateGenerationProgressUi();
}

void MainWindow::updateGenerationProgressUi()
{
    if (!m_generationProgress || !m_generationProgressDock || !m_generationController)
        return;
    const QString workspace = m_workspacePathEdit->text();
    const bool offline = m_v2Mode && (m_offlineProject || m_offlineWorkspace);
    if (!m_v2Mode || offline) {
        updateOutputGeneration(false);
        updateChat();
        return;
    }

    const auto phase = m_generationUiPhase;
    const bool phaseInFlight = phase == GenerationController::Phase::Preparing
        || phase == GenerationController::Phase::Composing
        || phase == GenerationController::Phase::Waiting
        || phase == GenerationController::Phase::Parsing
        || phase == GenerationController::Phase::Validating;
    const bool generating = m_generationController->state() == GenerationController::State::Generating
        || phaseInFlight;
    const bool idle = !generating && !m_plan && !m_reviewDialog && !m_v2Dialog
        && !isBackgroundBuildBusy();

    const int pendingCount = m_pendingReviewCount;
    const QString firstPendingNode = m_firstPendingNodeId;

    GenerationProgressState state;
    state.projectName = m_v2Accepted["readResult"].toObject()["document"].toObject()
                            ["projectName"].toString(QFileInfo(m_v2Directory).fileName());
    state.nodeId = m_generationNodeId.isEmpty() ? firstPendingNode : m_generationNodeId;
    const auto findNodeName = [this](const QString &id) -> QString {
        if (id.isEmpty())
            return {};
        if (m_v2CompileContext) {
            for (const auto &node : m_v2CompileContext->document.nodes) {
                if (node.id == id)
                    return node.name;
            }
        }
        for (const auto &node : m_generationSnapshot.nodes) {
            if (node.id == id)
                return node.name;
        }
        return {};
    };
    state.nodeName = findNodeName(state.nodeId);
    state.modelName = !m_generationActiveModel.isEmpty()
        ? m_generationActiveModel
        : (m_generationNodeId.isEmpty() && !m_firstPendingModel.isEmpty()
               ? m_firstPendingModel
               : AiProviderSettings::load(QSettings()).model);
    state.providerOrigin = m_generationActiveOrigin;
    state.completedCount = m_generationCompletedCount;
    state.totalCount = m_generationTotalCount;
    state.pendingReviewCount = pendingCount;
    state.phase = (m_generationUiPhase == GenerationController::Phase::Idle && pendingCount > 0)
        ? GenerationController::Phase::Reviewing
        : m_generationUiPhase;
    state.fromCache = m_generationLastFromCache;
    state.hasFollowingNodes = m_plan.has_value() && m_plan->remaining.size() > 1;
    state.requestDispatched = m_generationLastDispatched;
    state.canCancel = generating;
    state.canStopFollowing = state.hasFollowingNodes && (generating || m_reviewDialog != nullptr);
    state.canRetry = idle && m_retryContext.has_value()
        && (state.phase == GenerationController::Phase::Failed
            || state.phase == GenerationController::Phase::Rejected
            || state.phase == GenerationController::Phase::Cancelled);
    state.canResumeReview = idle && !firstPendingNode.isEmpty() && !m_reviewDialog
        && canUseV2BuildExport() && !workspace.trimmed().isEmpty();
    state.canDismiss = !generating && !m_plan.has_value() && !m_reviewDialog
        && state.phase != GenerationController::Phase::Idle;
    state.detailMessage = m_generationProgressDetail;

    m_generationProgress->setState(state);

    const bool showDock = !m_generationProgressDismissed
        && (state.phase != GenerationController::Phase::Idle || pendingCount > 0 || m_plan.has_value());
    updateOutputGeneration(showDock);
    updateChat();
}

void MainWindow::showValidationDiagnostics()
{
    const QVector<BlueprintDiagnostic> diagnostics = m_generationController->diagnostics();
    if (m_generationController->state() != GenerationController::State::Failed
        || diagnostics.isEmpty()) {
        return;
    }
    // A blueprint structure error is not an AI failure, so it gets its own report
    // instead of only the generic status bar message.
    ValidationDiagnosticsDialog dialog(diagnostics, this);
    dialog.exec();
}

void MainWindow::applyWorkspacePathEdit()
{
    const QString path = m_workspacePathEdit->text();
    if (!m_workspaceBrowser->setWorkspacePath(path)) {
        const QSignalBlocker blocked(m_workspacePathEdit);
        m_workspacePathEdit->setText(m_workspaceBrowser->workspacePath());
    }
}

void MainWindow::browseWorkspace()
{
    // Opening the picker must not commit a pending path through editingFinished.
    const QString inputBeforeDialog = m_workspacePathEdit->text();
    const quint64 epoch = m_projectEpoch;
    const bool inV2 = m_v2Mode;
    m_workspaceOperationPreflightActive = true;
    const QString activePath = m_workspaceBrowser->workspacePath();
    const QString initialDirectory = activePath.isEmpty()
        ? inputBeforeDialog : activePath;
    const QPointer<MainWindow> guard(this);
    const QString selected = QFileDialog::getExistingDirectory(
        this, tr("Select workspace directory"), initialDirectory);
    if (!guard)
        return;
    if (m_projectEpoch == epoch && m_v2Mode == inV2) {
        if (!selected.isEmpty() && m_workspaceBrowser->setWorkspacePath(selected)) {
            m_workspacePathEdit->setText(selected);
        } else {
            const QSignalBlocker blocked(m_workspacePathEdit);
            m_workspacePathEdit->setText(selected.isEmpty() ? inputBeforeDialog : activePath);
        }
    }
    m_workspaceOperationPreflightActive = false;
    m_workspaceOperationMousePressPending = false;
    m_deferredWorkspaceEdit = false;
}

void MainWindow::finishAbortedWorkspaceOperationClick()
{
    if (!m_workspaceOperationMousePressPending || m_workspaceOperationPreflightActive) return;
    m_workspaceOperationMousePressPending = false;
    if (!m_deferredWorkspaceEdit) return;
    m_deferredWorkspaceEdit = false;
    applyWorkspacePathEdit();
}

void MainWindow::focusOutputField(QLineEdit *field)
{
    showBuildOutput();
    m_buildDock->raise();
    m_advancedBuild->setChecked(true);
    field->setFocus(Qt::OtherFocusReason);
    field->selectAll();
    QTimer::singleShot(0, field, [this, field] {
        if (!field->hasFocus()) return;
        const auto center = field->mapTo(m_buildFormScroll->widget(), field->rect().center());
        m_buildFormScroll->ensureVisible(center.x(), center.y(), 0, field->height() / 2 + EditorTheme::SpaceSmall);
    });
}

void MainWindow::reportBuildFailure(const BuildResult &result)
{
    showBuildOutput();
    m_advancedBuild->setChecked(true);
    appendBuildLog(tr("Build failed: %1\n").arg(result.error));
    if (!m_lastBuildDirectory.isEmpty()) {
        m_failedBuild = std::make_shared<BuildRepair::Report>(BuildRepair::Report::fromFailure(
            result, m_workspacePathEdit->text(), m_lastBuildDirectory, isV2GenerationAvailable()));
        m_diagnoseBuild->show();
        const auto &issue = m_failedBuild->issues.first();
        if (result.buildStarted) appendBuildLog(issue.title() + QStringLiteral(" · ") + issue.advice() + '\n');
        updateGenerationUi();
    }
    const auto hint = [this](QLineEdit *field, const QString &message) {
        // A changed project or tool setting invalidates the old build context.
        if (m_lastBuildDirectory.isEmpty())
            appendBuildLog(message);
        else
            reportOutputIssue(field, message);
    };
    if (result.cmakeFailedToStart) {
        hint(m_cmakeExecutableEdit, tr("Cannot start CMake. Check the CMake executable in Advanced settings. Install CMake 3.22 or later and enter the full path to cmake.\n"));
        return;
    }
    // Build output includes both stages. Do not turn an earlier configure warning
    // into the diagnosis for an unrelated compiler or linker failure.
    if (result.buildStarted)
        return;
    const auto reported = [&result](const QString &token) {
        return result.standardOutput.contains(token, Qt::CaseInsensitive)
            || result.standardError.contains(token, Qt::CaseInsensitive);
    };
    if (reported("CMake 3.22 or higher is required"))
        hint(m_cmakeExecutableEdit, tr("Upgrade to CMake 3.22 or later. Check cmake --version and select the new executable in Advanced settings.\n"));
    else if (reported("does not match the generator used previously")
             || reported("does not match the source") || reported("where CMakeCache.txt was created"))
        hint(m_buildDirectoryEdit, tr("CMake cached a different source or generator. Choose a new empty build directory and retry.\n"));
    else if (reported("could not create named generator"))
        hint(m_generatorEdit, tr("Unknown generator. Run cmake --help for available names and enter one name, such as Ninja.\n"));
    else if (reported("CMAKE_MAKE_PROGRAM") || reported("unable to find a build program"))
        hint(m_generatorEdit, tr("Build tool unavailable. Install the selected generator's tool and add it to PATH. For Ninja, check ninja --version and restart the editor.\n"));
    else if (reported("Qt6Config.cmake") || reported("qt6-config.cmake") || reported("Qt6_FOUND")
             || reported("Qt6WidgetsConfig.cmake") || reported("Qt6TestConfig.cmake"))
        hint(m_qtPrefixEdit, tr("Qt 6 was not found or is incomplete. Set Qt installation to the matching kit root containing lib/cmake/Qt6. Check Qt Widgets and Qt Test.\n"));
    else if (reported("CMAKE_CXX_COMPILER") || reported("C++ compiler identification is unknown"))
        hint(m_configureArgumentsEdit, tr("Install a C++ compiler matching your Qt kit and add it to PATH. For MinGW, check g++ --version and restart the editor.\n"));
    else if (BuildEnvironment::classifyBuildFailure(result, nullptr, m_generatorEdit->text().trimmed())
             == BuildFailureCategory::AbiMismatch)
        hint(m_qtPrefixEdit, tr("Toolchain ABI or architecture mismatch. Choose a generator, Qt6 kit and compiler with the same ABI and architecture, then use a new build directory.\n"));
}

void MainWindow::showBuildDiagnostics()
{
    if (!m_failedBuild || !m_diagnoseBuild->isEnabled() || findChild<BuildRepairDialog *>()) return;
    const auto current = [this, report = m_failedBuild, workspace = m_workspacePathEdit->text()] {
        if (m_failedBuild != report || !m_toolbarBuildAction->isEnabled()
            || m_workspacePathEdit->text() != workspace || !isV2GenerationAvailable()
            || m_workspaceBrowser->hasUnsavedChanges()) return false;
        const auto &compiled = *m_v2CompileContext;
        return verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText,
                                               compiled.sourceSha256, nullptr)
            && verifyV2GeneratedWorkspace(workspace, compiled.document, nullptr);
    };
    const auto beforeApply = [this, workspace = m_workspacePathEdit->text()](QString *error) {
        return !m_beforeWorkspaceChange
            || m_beforeWorkspaceChange(workspace, tr("Before applying a build repair"), error);
    };
    BuildRepairDialog::Context context{m_generationController->clientFactory(), current, beforeApply};
    auto *dialog = new BuildRepairDialog(*m_failedBuild, std::move(context), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &BuildRepairDialog::repairApplied, this, [this](bool rebuild) {
        invalidateBuild();
        if (m_workspaceDock->isVisible() && !m_workspaceBrowser->hasUnsavedChanges())
            m_workspaceBrowser->refresh();
        appendBuildLog(tr("Reviewed repair saved as a local edit.\n"));
        updateModePermissions();
        if (rebuild) startBuild();
    });
    dialog->open();
}

void MainWindow::reportOutputIssue(QLineEdit *field, const QString &message)
{
    if (m_v2Mode) m_v2View->setOperationStatus({});
    appendBuildLog(message.endsWith('\n') ? message : message + '\n');
    statusBar()->showMessage(message.trimmed());
    showBuildOutput(message, field);
    if (field) focusOutputField(field);
}

bool MainWindow::validateOutputDirectories(QLineEdit *destination)
{
    const bool exporting = destination == m_exportTargetEdit;
    const auto fail = [this, exporting](QLineEdit *field, const QString &detail) {
        reportOutputIssue(field, exporting ? tr("Export failed: %1\n").arg(detail)
                                           : tr("Build request rejected: %1\n").arg(detail));
        return false;
    };
    const auto workspace = m_workspacePathEdit->text();
    const auto &compiled = *m_v2CompileContext;
    QString error;
    if (!validateWorkspacePath(workspace, true, compiled.directory, compiled.canonicalDirectory, &error))
        return fail(m_workspacePathEdit, error);
    if (!validateV2OutputPath(destination->text(), exporting, compiled.directory, compiled.canonicalDirectory,
                              exporting ? tr("Export directory") : tr("Build directory"), &error))
        return fail(destination, error);
    if (outputFoldersOverlap(m_buildDirectoryEdit->text(), m_exportTargetEdit->text())) {
        return fail(destination, tr("Choose separate build and export folders. Neither folder can contain the other."));
    }
    if (m_deployTargetEdit && outputFoldersOverlap(destination->text(), m_deployTargetEdit->text())) {
        return fail(destination, exporting
            ? tr("Choose an export folder outside the deployment folder.")
            : tr("Choose a build folder outside the deployment folder."));
    }
    if (m_deployService && outputFoldersOverlap(destination->text(), m_deployService->activeTargetDirectory())) {
        return fail(destination, exporting
            ? tr("Choose an export folder outside the active deployment directory.")
            : tr("Choose a build folder outside the active deployment directory."));
    }
    return true;
}

void MainWindow::clearCompletedExport()
{
    m_lastExportIdentity.clear();
    m_openExportFolder->hide();
}

bool MainWindow::prepareWorkspaceOperation()
{
    if (m_exportInFlight || m_buildEnvironmentPreparing || m_detectInFlight
        || (m_deployService && m_deployService->isRunning())) return false;
    if (!m_v2Operation.isEmpty()) return false;
    const bool inV2 = m_v2Mode;
    if (inV2 && !canUseV2BuildExport()) return false;
    showBuildOutput();
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    const auto current = [this, inV2, epoch, v2DocEpoch, v2Semantic] {
        if (!m_v2Operation.isEmpty() || m_v2Mode != inV2 || m_projectEpoch != epoch) return false;
        if (inV2) return m_v2DocumentEpoch == v2DocEpoch && m_v2SemanticEpoch == v2Semantic && canUseV2BuildExport();
        return true;
    };
    m_workspaceOperationPreflightActive = true;
    const auto cleanup = qScopeGuard([this] {
        m_workspaceOperationPreflightActive = false;
        m_workspaceOperationMousePressPending = false;
        m_deferredWorkspaceEdit = false;
    });
    const QString target = m_workspacePathEdit->text();
    // Both callers validate the paths and disk snapshot before doing any work.
    // An unchanged, clean browser has no switch or save prompt to guard.
    if (!target.trimmed().isEmpty() && target == m_workspaceBrowser->workspacePath()
        && !m_workspaceBrowser->hasUnsavedChanges())
        return current();
    if (inV2) {
        QString pathError;
        if (!validateWorkspacePath(target, /*mustExist=*/true, m_v2CompileContext->directory,
                                  m_v2CompileContext->canonicalDirectory, &pathError)) {
            reportOutputIssue(m_workspacePathEdit, pathError);
            return false;
        }
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory, m_v2CompileContext->sourceText,
                                            m_v2CompileContext->sourceSha256, &diskError)) {
            appendBuildLog(diskError + QLatin1Char('\n'));
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return false;
        }
    }
    const bool switched = m_workspaceBrowser->setWorkspacePath(target);
    // Both source prompts may dispatch a Reader reply or another project transition.
    if (!current()) return false;
    if (!switched) {
        const QSignalBlocker blocked(m_workspacePathEdit);
        m_workspacePathEdit->setText(m_workspaceBrowser->workspacePath());
    }
    const bool ready = switched && m_workspaceBrowser->requestCanDiscardChanges();
    return current() && ready;
}

void MainWindow::startBuild(bool runAfterBuild)
{
    if (isBackgroundBuildBusy()) return;
    if (runAfterBuild && !m_v2Mode) return;
    const bool hadBuild = m_failedBuild || !m_runtime->executablePath().isEmpty()
        || !m_runtime->unavailableReason().isEmpty();
    invalidateBuild();
    if (hadBuild) updateGenerationUi();
    const bool inV2 = m_v2Mode;
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    if (!prepareWorkspaceOperation()) return;
    BuildRequest request;
    const QString workspace = m_workspacePathEdit->text();
    request.buildDirectory = m_buildDirectoryEdit->text();
    if (workspace.isEmpty() || request.buildDirectory.isEmpty()) {
        reportOutputIssue(workspace.isEmpty() ? m_workspacePathEdit : m_buildDirectoryEdit,
                          tr("Build request rejected: workspace and build paths must not be empty.\n"));
        return;
    }
    if (inV2) {
        if (!m_v2Mode || m_projectEpoch != epoch || m_v2DocumentEpoch != v2DocEpoch
            || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())
            return;
        QString pathError;
        if (!validateOutputDirectories(m_buildDirectoryEdit)) return;
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory, m_v2CompileContext->sourceText,
                                            m_v2CompileContext->sourceSha256, &diskError)) {
            m_advancedBuild->setChecked(true);
            appendBuildLog(tr("Build request rejected: %1\n").arg(diskError));
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        if (!verifyV2GeneratedWorkspace(workspace, m_v2CompileContext->document, &pathError)) {
            reportOutputIssue(m_workspacePathEdit, tr("Build request rejected: %1\n").arg(pathError));
            return;
        }
        m_v2View->setOperationStatus({});
    }
    // Another project may have been saved here since this path was set.
    if (ProjectPaths::conflictsWithBlueprint(request.buildDirectory)) {
        const auto issue = tr("The build directory contains a blueprint project. Choose a different build directory.");
        m_advancedBuild->setChecked(true);
        appendBuildLog(tr("Build request rejected: %1\n").arg(issue));
        statusBar()->showMessage(issue);
        if (inV2) m_v2View->setOperationStatus(issue);
        m_buildDirectoryEdit->setFocus();
        m_buildDirectoryEdit->selectAll();
        return;
    }
    request.sourceDirectory = QDir(workspace)
                                  .filePath(QStringLiteral("generated-project"));
    const auto settings = currentExplicitBuildSettings();
    const auto kind = BuildEnvironment::generatorKindFromName(settings.generator);
    // Explicit toolchain fields are usable before the first detection. Keep the
    // raw CMake path available for custom generators and scripted builds.
    const bool manualPlan = kind != GeneratorKind::Unknown
        && (!settings.qtPrefixPath.isEmpty() || !settings.mingwBinDir.isEmpty()
            || !settings.vsInstallationPath.isEmpty() || !settings.ninjaExecutable.isEmpty());
    if ((!m_selectedPresetId.isEmpty() && m_buildEnvironmentDetected) || manualPlan) {
        auto snapshot = currentTrustedSnapshot();
        if (kind == GeneratorKind::Ninja && !snapshot.ninja.found && settings.ninjaExecutable.isEmpty()) {
            snapshot.ninja.executablePath = QStandardPaths::findExecutable(QStringLiteral("ninja"));
            snapshot.ninja.found = !snapshot.ninja.executablePath.isEmpty();
        }
        const ResolvedBuildPlan resolved = BuildEnvironment::resolveBuildPlan(
            request.sourceDirectory, QDir::cleanPath(request.buildDirectory), settings, snapshot);
        if (!resolved.valid) {
            m_advancedBuild->setChecked(true);
            QLineEdit *field = m_generatorEdit;
            switch (resolved.failureCategory) {
            case BuildFailureCategory::MissingCMake:
            case BuildFailureCategory::UnsupportedCMakeVersion: field = m_cmakeExecutableEdit; break;
            case BuildFailureCategory::MissingQt6:
            case BuildFailureCategory::AbiMismatch: field = m_qtPrefixEdit; break;
            case BuildFailureCategory::MissingCompiler: field = m_mingwBinDirEdit; break;
            case BuildFailureCategory::MissingVcvars: field = m_vsInstallationPathEdit; break;
            case BuildFailureCategory::MissingBuildTool:
            case BuildFailureCategory::MissingGenerator: field = m_ninjaPathEdit; break;
            case BuildFailureCategory::CacheConflict:
            case BuildFailureCategory::InvalidBuildConfiguration: field = m_buildDirectoryEdit; break;
            default: break;
            }
            reportOutputIssue(field, tr("Build request rejected: %1\n").arg(resolved.error));
            showBuildRecovery(request.sourceDirectory, resolved.error,
                              resolved.failureCategory == BuildFailureCategory::CacheConflict);
            return;
        }
        request.cmakeExecutable = resolved.cmakeExecutable;
        request.configureArguments = resolved.configureArguments;
        request.buildArguments = resolved.buildArguments;
        if (resolved.requiresVcvarsCapture) {
            // Capturing vcvarsall spawns cmd.exe; run it on a worker thread so
            // the editor UI stays responsive, then re-check the current state.
            const QString signature = explicitBuildSettingsKey(currentExplicitBuildSettings());
            const quint64 requestId = ++m_buildEnvironmentRequestId;
            m_buildEnvironmentPreparing = true;
            appendBuildLog(tr("Preparing the Visual Studio build environment...\n"));
            updateModePermissions();
            struct VcvarsResult {
                QProcessEnvironment environment;
                QString error;
            };
            const auto vcvarsResult = std::make_shared<VcvarsResult>();
            auto *worker = QThread::create([resolved, vcvarsResult] {
                vcvarsResult->environment = BuildEnvironment::buildProcessEnvironmentForBuild(
                    resolved, QProcessEnvironment::systemEnvironment(), &vcvarsResult->error);
            });
            trackBackgroundThread(worker);
            connect(worker, &QThread::finished, this,
                [this, requestId, signature, workspace, vcvarsResult, request, runAfterBuild, inV2,
                 epoch, v2DocEpoch, v2Semantic] {
                    if (requestId != m_buildEnvironmentRequestId || !m_buildEnvironmentPreparing) {
                        updateModePermissions();
                        return;
                    }
                    m_buildEnvironmentPreparing = false;
                    const bool generating = m_generationController
                        && m_generationController->state() == GenerationController::State::Generating;
                    const bool current = m_v2Mode == inV2 && m_projectEpoch == epoch
                        && (!inV2 || (m_v2DocumentEpoch == v2DocEpoch
                                      && m_v2SemanticEpoch == v2Semantic
                                      && canUseV2BuildExport()))
                        && m_workspacePathEdit->text() == workspace
                        && m_buildDirectoryEdit->text() == request.buildDirectory
                        && explicitBuildSettingsKey(currentExplicitBuildSettings()) == signature
                        && !isBackgroundBuildBusy()
                        && !generating && !m_plan && !m_reviewDialog && !m_v2Dialog
                        && !m_workspaceBrowser->hasUnsavedChanges()
                        && m_v2Operation.isEmpty();
                    if (!current) {
                        appendBuildLog(tr("Build request cancelled because settings changed while preparing the environment.\n"));
                        updateModePermissions();
                        return;
                    }
                    if (vcvarsResult->environment.isEmpty() || !vcvarsResult->error.isEmpty()) {
                        const QString detail = vcvarsResult->error.isEmpty()
                            ? tr("Could not prepare the Visual Studio build environment.")
                            : vcvarsResult->error;
                        updateModePermissions();
                        reportOutputIssue(m_vsInstallationPathEdit,
                            tr("Build request rejected: %1\n").arg(detail));
                        return;
                    }
                    if (inV2) {
                        if (!validateOutputDirectories(m_buildDirectoryEdit)) {
                            updateModePermissions();
                            return;
                        }
                        QString diskError;
                        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory,
                                                            m_v2CompileContext->sourceText,
                                                            m_v2CompileContext->sourceSha256, &diskError)) {
                            m_advancedBuild->setChecked(true);
                            appendBuildLog(tr("Build request rejected: %1\n").arg(diskError));
                            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
                            return;
                        }
                        QString pathError;
                        if (!verifyV2GeneratedWorkspace(workspace, m_v2CompileContext->document, &pathError)) {
                            updateModePermissions();
                            reportOutputIssue(m_workspacePathEdit,
                                tr("Build request rejected: %1\n").arg(pathError));
                            return;
                        }
                    }
                    if (ProjectPaths::conflictsWithBlueprint(request.buildDirectory)) {
                        const auto issue = tr("The build directory contains a blueprint project. Choose a different build directory.");
                        m_advancedBuild->setChecked(true);
                        appendBuildLog(tr("Build request rejected: %1\n").arg(issue));
                        statusBar()->showMessage(issue);
                        if (inV2) m_v2View->setOperationStatus(issue);
                        m_buildDirectoryEdit->setFocus();
                        m_buildDirectoryEdit->selectAll();
                        updateModePermissions();
                        return;
                    }
                    BuildRequest prepared = request;
                    prepared.environment = vcvarsResult->environment;
                    beginBuildRequest(prepared, runAfterBuild, inV2, epoch, v2DocEpoch, v2Semantic);
                }, Qt::QueuedConnection);
            worker->start();
            return;
        }
        QString environmentError;
        const QProcessEnvironment environment = BuildEnvironment::buildProcessEnvironmentForBuild(
            resolved, QProcessEnvironment::systemEnvironment(), &environmentError);
        if (environment.isEmpty() || !environmentError.isEmpty()) {
            reportOutputIssue(m_vsInstallationPathEdit, tr("Build request rejected: %1\n").arg(environmentError));
            return;
        }
        request.environment = environment;
    } else {
        request.cmakeExecutable = m_cmakeExecutableEdit->text();
        request.configureArguments = QProcess::splitCommand(m_configureArgumentsEdit->text());
        const auto generator = m_generatorEdit->text().trimmed();
        if (generator.startsWith(QLatin1Char('-'))) {
            reportOutputIssue(m_generatorEdit, tr("Enter a CMake generator name such as Ninja, without command-line options."));
            return;
        }
        if (!generator.isEmpty())
            request.configureArguments << "-G" << generator;
        if (!m_qtPrefixEdit->text().isEmpty())
            request.configureArguments << "-DCMAKE_PREFIX_PATH=" + m_qtPrefixEdit->text();
        request.buildArguments = m_buildArguments;
        if (kind == GeneratorKind::VisualStudio && !settings.generatorPlatform.isEmpty()
            && request.configureArguments.filter(QRegularExpression(QStringLiteral("^-A"))).isEmpty())
            request.configureArguments << "-A" << settings.generatorPlatform;
        if (!settings.buildConfiguration.isEmpty()) {
            if (BuildEnvironment::isMultiConfigGeneratorName(generator)) {
                if (request.buildArguments.filter(QRegularExpression(QStringLiteral("^--config(=|$)"))).isEmpty())
                    request.buildArguments << "--config" << settings.buildConfiguration;
            } else if (kind != GeneratorKind::Unknown
                       && !request.configureArguments.join(' ').contains(QStringLiteral("CMAKE_BUILD_TYPE"))) {
                request.configureArguments << "-DCMAKE_BUILD_TYPE=" + settings.buildConfiguration;
            }
        }
        if (inV2) {
            // Use the final command line. The Advanced fields can supply
            // the generator, platform, configuration or Qt path directly.
            const auto conflict = BuildEnvironment::detectManualCacheConflict(
                request.sourceDirectory, request.buildDirectory, request.configureArguments);
            if (conflict.hasConflict) {
                const auto detail = conflict.reasons.join(QLatin1Char('\n'));
                reportOutputIssue(m_buildDirectoryEdit, tr("Build request rejected: %1\n").arg(detail));
                showBuildRecovery(request.sourceDirectory, detail, true);
                return;
            }
        }
    }
    beginBuildRequest(request, runAfterBuild, inV2, epoch, v2DocEpoch, v2Semantic);
}

void MainWindow::beginBuildRequest(const BuildRequest &request, bool runAfterBuild, bool inV2,
                                   quint64 epoch, quint64 v2DocEpoch, quint64 v2Semantic)
{
    QString error;
    appendBuildLog(tr("Starting configure for %1\n").arg(request.sourceDirectory));
    m_buildProjectButton->setEnabled(false);
    m_toolbarBuildAction->setEnabled(false);
    if (m_v2Mode != inV2 || m_projectEpoch != epoch
        || (inV2 && (m_v2DocumentEpoch != v2DocEpoch || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport()))) {
        updateModePermissions();
        return;
    }
    m_openBuildFolder->hide();
    m_lastBuildDirectory = QFileInfo(request.buildDirectory).absoluteFilePath();
    if (inV2) m_pendingBuild = request;
    m_runAfterBuild = runAfterBuild;
    using Field = BuildService::InvalidField;
    Field invalidField = Field::None;
    if (!m_buildService->start(request, &error, &invalidField)) {
        m_runAfterBuild = false;
        m_pendingBuild.reset();
        updateModePermissions();
        QLineEdit *field = nullptr;
        switch (invalidField) {
        case Field::CMakeExecutable:
            field = m_cmakeExecutableEdit;
            if (request.cmakeExecutable.trimmed().isEmpty())
                error = tr("Enter cmake or the full path to the CMake executable.");
            break;
        case Field::ConfigureArguments:
            field = m_configureArgumentsEdit;
            appendBuildLog(error + '\n');
            error = tr("Remove the reserved CMake option. Use the directory fields for source and build paths.");
            break;
        case Field::BuildDirectory: field = m_buildDirectoryEdit; break;
        case Field::SourceDirectory: field = m_workspacePathEdit; break;
        case Field::None: break;
        }
        reportOutputIssue(field, tr("Build request rejected: %1\n").arg(error));
        return;
    }
    updateModePermissions();
}

void MainWindow::startBuildAndRun()
{
    if (!m_v2Mode || isBackgroundBuildBusy()) return;
    startBuild(true);
}

ExplicitBuildSettings MainWindow::currentExplicitBuildSettings() const
{
    ExplicitBuildSettings values;
    values.cmakeExecutable = m_cmakeExecutableEdit->text().trimmed();
    values.generator = m_generatorEdit->text().trimmed();
    values.generatorPlatform = m_generatorPlatformEdit ? m_generatorPlatformEdit->text().trimmed() : QString();
    values.buildConfiguration = m_buildConfigurationCombo ? m_buildConfigurationCombo->currentText().trimmed() : QString();
    values.qtPrefixPath = m_qtPrefixEdit->text().trimmed();
    values.ninjaExecutable = m_ninjaPathEdit ? m_ninjaPathEdit->text().trimmed() : QString();
    values.windeployqtExecutable = m_windeployqtEdit ? m_windeployqtEdit->text().trimmed() : QString();
    values.mingwBinDir = m_mingwBinDirEdit ? m_mingwBinDirEdit->text().trimmed() : QString();
    values.vsInstallationPath = m_vsInstallationPathEdit ? m_vsInstallationPathEdit->text().trimmed() : QString();
    values.selectedPresetId = m_selectedPresetId;
    values.extraConfigureArguments = QProcess::splitCommand(m_configureArgumentsEdit->text());
    values.extraBuildArguments = m_buildArguments;
    return values;
}

BuildEnvironmentSnapshot MainWindow::currentTrustedSnapshot() const
{
    BuildEnvironmentSnapshot snapshot = m_buildEnvironment;
    const auto addKit = [&snapshot](const QString &path) {
        if (path.trimmed().isEmpty()) return;
        QString error;
        QtKitInfo kit = BuildEnvironment::inspectQtKit(path.trimmed(), &error);
        if (!kit.valid) return;
        kit.source = QStringLiteral("explicit");
        for (const QtKitInfo &existing : snapshot.qtKits) {
            if (existing.rootDir.compare(kit.rootDir, Qt::CaseInsensitive) == 0) return;
        }
        snapshot.qtKits.prepend(kit);
    };
    if (m_qtPrefixEdit) addKit(m_qtPrefixEdit->text());
    const auto addMinGW = [&snapshot](const QString &binDir) {
        if (binDir.trimmed().isEmpty()) return;
        const MinGWToolchainInfo toolchain = BuildEnvironment::inspectMinGWBinDirectory(binDir.trimmed());
        if (!toolchain.valid || toolchain.binDir.isEmpty()) return;
        for (const MinGWToolchainInfo &existing : snapshot.mingwToolchains) {
            if (existing.binDir.compare(toolchain.binDir, Qt::CaseInsensitive) == 0) return;
        }
        snapshot.mingwToolchains.prepend(toolchain);
    };
    if (m_mingwBinDirEdit) addMinGW(m_mingwBinDirEdit->text());
    const QStringList args = QProcess::splitCommand(m_configureArgumentsEdit->text());
    for (int i = 0; i < args.size(); ++i) {
        QString value;
        const QString &arg = args.at(i);
        if (arg == QStringLiteral("-D") && i + 1 < args.size()) value = args.at(++i);
        else if (arg.startsWith(QStringLiteral("-D")) && arg.size() > 2) value = arg.mid(2);
        const int eq = value.indexOf(QLatin1Char('='));
        if (eq <= 0) continue;
        QString name = value.left(eq);
        const int colon = name.indexOf(QLatin1Char(':'));
        if (colon > 0) name = name.left(colon);
        if (name == QStringLiteral("CMAKE_CXX_COMPILER")) {
            addMinGW(QFileInfo(value.mid(eq + 1)).absolutePath());
            continue;
        }
        if (name != QStringLiteral("Qt6_DIR") && name != QStringLiteral("CMAKE_PREFIX_PATH")) continue;
        QString path = value.mid(eq + 1);
        if (name == QStringLiteral("CMAKE_PREFIX_PATH"))
            path = path.split(QDir::listSeparator(), Qt::SkipEmptyParts).value(0);
        addKit(path);
    }
    return snapshot;
}

void MainWindow::detectBuildEnvironment()
{
    if (!m_detectBuildEnvironmentButton || !m_v2Operation.isEmpty() || isBackgroundBuildBusy()) return;
    DetectionOptions options;
    options.explicitSettings = currentExplicitBuildSettings();
    options.environment = QProcessEnvironment::systemEnvironment();
    const QString signature = explicitBuildSettingsKey(options.explicitSettings);
    options.explicitSettings.selectedPresetId.clear();
    const quint64 requestId = ++m_detectRequestId;
    m_detectInFlight = true;
    m_buildEnvironmentStatus->setText(tr("Detecting installed toolchains..."));
    updateModePermissions();
    const auto detectResult = std::make_shared<BuildEnvironmentSnapshot>();
    auto *worker = QThread::create([options, detectResult] {
        *detectResult = BuildEnvironment::detect(options);
    });
    trackBackgroundThread(worker);
    connect(worker, &QThread::finished, this, [this, requestId, signature, detectResult] {
        if (requestId != m_detectRequestId || !m_detectInFlight) {
            updateModePermissions();
            return;
        }
        m_detectInFlight = false;
        const ExplicitBuildSettings requested = currentExplicitBuildSettings();
        if (explicitBuildSettingsKey(requested) != signature) {
            m_buildEnvironmentStatus->setText(
                tr("Build settings changed during detection. Detect again to refresh the toolchain list."));
            updateModePermissions();
            return;
        }
        m_buildEnvironment = *detectResult;
        m_buildEnvironmentDetected = true;
        updateBuildEnvironmentUi();
        updateModePermissions();
    }, Qt::QueuedConnection);
    worker->start();
}

QString MainWindow::recommendedBuildDirectory() const
{
    const auto current = m_buildDirectoryEdit->text().trimmed();
    if (!QDir::isAbsolutePath(current) || m_v2Directory.isEmpty()) return {};
    const auto candidate = BuildEnvironment::suggestNewBuildDirectory(
        current, QFileInfo(m_qtPrefixEdit->text().trimmed()).fileName());
    QString error;
    if (candidate.isEmpty() || QFileInfo::exists(candidate)
        || !validateV2OutputPath(candidate, false, m_v2Directory, m_v2CanonicalDirectory,
                                 tr("Build directory"), &error)
        || ProjectPaths::conflictsWithBlueprint(candidate)
        || outputFoldersOverlap(candidate, m_workspacePathEdit->text())
        || outputFoldersOverlap(candidate, m_exportTargetEdit->text())
        || outputFoldersOverlap(candidate, m_deployTargetEdit->text())) return {};
    return candidate;
}

void MainWindow::showBuildRecovery(const QString &source, const QString &details, bool cacheConflict)
{
    auto *box = new QMessageBox(QMessageBox::Warning, tr("Build setup"), {}, QMessageBox::Cancel, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setObjectName("buildRecoveryDialog");
    box->setTextFormat(Qt::PlainText);
    box->setText(cacheConflict
        ? tr("The build folder has incompatible or unreadable CMake settings. Choose a fresh folder or restore a matching toolchain.")
        : tr("The selected build tools cannot be used together. Detect installed tools and choose a compatible kit."));
    box->setInformativeText(tr("Your blueprint and source are unchanged. No AI request is needed. Check the settings, then build again."));
    box->setDetailedText(details);
    if (cacheConflict) {
        const auto suggested = recommendedBuildDirectory();
        if (!suggested.isEmpty()) {
            auto *use = box->addButton(tr("Use new folder"), QMessageBox::ActionRole);
            use->setObjectName("useRecommendedBuildDirectory");
            use->setToolTip(QDir::toNativeSeparators(suggested));
            connect(use, &QPushButton::clicked, this, [this, suggested] {
                if (recommendedBuildDirectory() == suggested) m_buildDirectoryEdit->setText(suggested);
                else reportOutputIssue(m_buildDirectoryEdit, tr("Choose a new local build folder outside the project, workspace and export folder."));
            });
        }
        // Only offer installed presets that pass the normal resolver. Never run paths read from a cache.
        const auto folder = m_buildDirectoryEdit->text();
        const auto cache = BuildEnvironment::inspectCMakeCache(folder);
        for (const auto &preset : m_buildEnvironment.presets) {
            if (!cache.readable || preset.generatorName != cache.generator) continue;
            auto settings = currentExplicitBuildSettings();
            settings.selectedPresetId = preset.id;
            settings.generator = preset.generatorName;
            settings.generatorPlatform = preset.generatorPlatform;
            settings.qtPrefixPath = preset.qtKit.rootDir;
            settings.ninjaExecutable = preset.ninjaPath;
            settings.mingwBinDir = preset.mingwBinDir;
            settings.vsInstallationPath = preset.vsInstallationPath;
            settings.cmakeExecutable = m_buildEnvironment.cmake.executablePath;
            settings.buildConfiguration = cache.buildType.isEmpty() ? preset.defaultBuildConfiguration : cache.buildType;
            if (!BuildEnvironment::resolveBuildPlan(source, folder, settings, m_buildEnvironment).valid) continue;
            auto *restore = box->addButton(tr("Restore kit"), QMessageBox::ActionRole);
            restore->setToolTip(preset.displayName);
            connect(restore, &QPushButton::clicked, this, [this, settings, source, folder] {
                const int index = m_buildPresetCombo->findData(settings.selectedPresetId);
                if (index < 0 || folder != m_buildDirectoryEdit->text()
                    || !BuildEnvironment::resolveBuildPlan(source, folder, settings, m_buildEnvironment).valid) return;
                m_buildPresetCombo->setCurrentIndex(index);
                applySelectedBuildPreset();
                m_buildConfigurationCombo->setCurrentText(settings.buildConfiguration);
            });
            break;
        }
        auto *browse = box->addButton(tr("Browse..."), QMessageBox::ActionRole);
        connect(browse, &QPushButton::clicked, m_browseBuild, &QPushButton::click, Qt::QueuedConnection);
    }
    auto *detect = box->addButton(tr("Detect"), QMessageBox::ActionRole);
    connect(detect, &QPushButton::clicked, m_detectBuildEnvironmentButton, &QPushButton::click, Qt::QueuedConnection);
    box->setDefaultButton(QMessageBox::Cancel);
    box->open();
}

void MainWindow::applySelectedBuildPreset()
{
    if (!m_buildPresetCombo) return;
    const QString id = m_buildPresetCombo->currentData().toString();
    if (id.isEmpty()) return;
    const QScopedValueRollback<bool> applyingPreset(m_applyingBuildPreset, true);
    for (const ToolchainPreset &preset : m_buildEnvironment.presets) {
        if (preset.id != id) continue;
        m_selectedPresetId = preset.id;
        if (!m_buildEnvironment.cmake.executablePath.isEmpty())
            m_cmakeExecutableEdit->setText(m_buildEnvironment.cmake.executablePath);
        m_generatorEdit->setText(preset.generatorName);
        m_generatorPlatformEdit->setText(preset.generatorPlatform);
        if (!preset.defaultBuildConfiguration.isEmpty())
            m_buildConfigurationCombo->setCurrentText(preset.defaultBuildConfiguration);
        m_qtPrefixEdit->setText(preset.qtKit.rootDir);
        m_ninjaPathEdit->setText(preset.ninjaPath);
        m_mingwBinDirEdit->setText(preset.mingwBinDir);
        m_vsInstallationPathEdit->setText(preset.vsInstallationPath);
        if (!preset.qtKit.windeployqtPath.isEmpty())
            m_windeployqtEdit->setText(preset.qtKit.windeployqtPath);
        appendBuildLog(tr("Selected toolchain: %1\n").arg(preset.displayName));
        break;
    }
    updateBuildEnvironmentUi();
}

void MainWindow::updateBuildEnvironmentUi()
{
    if (!m_buildPresetCombo) return;
    const QSignalBlocker blocker(m_buildPresetCombo);
    m_buildPresetCombo->clear();
    for (const ToolchainPreset &preset : m_buildEnvironment.presets) {
        const QString label = preset.recommended
            ? tr("%1 (Recommended)").arg(preset.displayName) : preset.displayName;
        m_buildPresetCombo->addItem(label, preset.id);
    }
    const int selected = m_buildPresetCombo->findData(m_selectedPresetId);
    if (selected < 0) m_selectedPresetId.clear();
    m_buildPresetCombo->setPlaceholderText(tr("Detected toolchain"));
    m_buildPresetCombo->setCurrentIndex(selected);
    m_buildPresetCombo->setEnabled(!m_buildEnvironment.presets.isEmpty());
    QStringList lines;
    if (m_buildEnvironment.cmake.found)
        lines << tr("CMake %1: %2").arg(m_buildEnvironment.cmake.versionString, m_buildEnvironment.cmake.executablePath);
    if (!m_buildEnvironment.cmake.error.isEmpty())
        lines << m_buildEnvironment.cmake.error;
    lines << tr("%1 Qt6 kit(s), %2 MinGW toolchain(s), %3 compatible toolchain preset(s)")
                 .arg(m_buildEnvironment.qtKits.size())
                 .arg(m_buildEnvironment.mingwToolchains.size())
                 .arg(m_buildEnvironment.presets.size());
    if (m_buildEnvironment.presets.isEmpty())
        lines << tr("No compatible toolchain combination was found. Check the CMake, Qt6 kit, compiler and generator paths, then detect again.");
    lines << m_buildEnvironment.diagnostics;
    lines.removeAll(QString());
    m_buildEnvironmentStatus->setText(lines.join(QLatin1Char('\n')));
}

void MainWindow::deployApplication()
{
    if (!m_deployService || isBackgroundBuildBusy())
        return;
    if (!m_v2Mode || !canUseV2BuildExport()) return;
    const QString executable = m_runtime->executablePath();
    const auto kit = m_runtime->trustedQtKit();
    const auto digest = m_runtime->executableDigest();
    if (executable.isEmpty() || !kit) {
        reportOutputIssue(m_deployTargetEdit, tr("Deployment failed: %1\n").arg(
            tr("Build the generated application with a matching Qt6 kit before deploying it.")));
        return;
    }
    QString target = m_deployTargetEdit->text().trimmed();
    const quint64 epoch = m_projectEpoch;
    const quint64 docEpoch = m_v2DocumentEpoch;
    const quint64 semanticEpoch = m_v2SemanticEpoch;
    if (target.isEmpty()) {
        target = QFileDialog::getExistingDirectory(this, tr("New or empty deployment folder"),
                                                   QFileInfo(executable).absolutePath());
        if (target.isEmpty() || epoch != m_projectEpoch || docEpoch != m_v2DocumentEpoch
            || semanticEpoch != m_v2SemanticEpoch || !canUseV2BuildExport() || isBackgroundBuildBusy())
            return;
        m_deployTargetEdit->setText(target);
    }
    const auto validateDeployTarget = [&](QString *workspaceOut) -> bool {
        QString error;
        const auto workspace = m_workspacePathEdit->text();
        const auto &compiled = *m_v2CompileContext;
        if (!validateWorkspacePath(workspace, true, compiled.directory, compiled.canonicalDirectory, &error)) {
            reportOutputIssue(m_workspacePathEdit, tr("Deployment failed: %1\n").arg(error));
            return false;
        }
        if (!validateV2OutputPath(target, /*mustExist=*/false, compiled.directory, compiled.canonicalDirectory,
                                  tr("Deployment directory"), &error)) {
            reportOutputIssue(m_deployTargetEdit, tr("Deployment failed: %1\n").arg(error));
            return false;
        }
        if (ProjectPaths::conflictsWithBlueprint(target)) {
            reportOutputIssue(m_deployTargetEdit, tr("Deployment failed: %1\n").arg(
                tr("The deployment directory contains a blueprint project. Choose a different deployment directory.")));
            return false;
        }
        if (outputFoldersOverlap(target, workspace)
            || outputFoldersOverlap(target, m_workspaceBrowser->workspacePath())) {
            reportOutputIssue(m_deployTargetEdit, tr("Deployment failed: %1\n").arg(
                tr("Choose a deployment folder outside the generated workspace.")));
            return false;
        }
        if (outputFoldersOverlap(target, m_runtime->buildDirectory())
            || outputFoldersOverlap(target, m_buildDirectoryEdit->text())
            || outputFoldersOverlap(target, QFileInfo(executable).absolutePath())) {
            reportOutputIssue(m_deployTargetEdit, tr("Deployment failed: %1\n").arg(
                tr("Choose a deployment folder outside the build directory.")));
            return false;
        }
        if (outputFoldersOverlap(target, m_exportTargetEdit->text())) {
            reportOutputIssue(m_deployTargetEdit, tr("Deployment failed: %1\n").arg(
                tr("Choose a deployment folder outside the export folder. Export copies source; deployment copies a built application.")));
            return false;
        }
        if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &error)
            || !verifyV2GeneratedWorkspace(workspace, compiled.document, &error)) {
            appendBuildLog(tr("Deployment failed: %1\n").arg(error));
            return false;
        }
        if (workspaceOut) *workspaceOut = workspace;
        return true;
    };
    if (!validateDeployTarget(nullptr)) return;
    QMessageBox notice(QMessageBox::Question, tr("Deploy Qt runtime"),
        tr("Copy the built application and Qt runtime files into a new folder using the matching windeployqt?\n\n%1\n\n%2")
            .arg(QDir::toNativeSeparators(target), BuildDeployService::defaultLicenseNotice()),
        QMessageBox::Yes | QMessageBox::Cancel, this);
    notice.setTextFormat(Qt::PlainText);
    notice.setDefaultButton(QMessageBox::Yes);
    if (notice.exec() != QMessageBox::Yes || epoch != m_projectEpoch || docEpoch != m_v2DocumentEpoch
        || semanticEpoch != m_v2SemanticEpoch || !canUseV2BuildExport()
        || target != m_deployTargetEdit->text().trimmed() || isBackgroundBuildBusy()) return;
    if (!m_runtime->trustedQtKit() || kit->rootDir != m_runtime->trustedQtKit()->rootDir
        || executable != m_runtime->executablePath() || digest != m_runtime->executableDigest()
        || !m_runtime->matchesRecordedBuild()) {
        reportOutputIssue(m_deployTargetEdit, QCoreApplication::translate("RuntimeLauncher",
            "The built application changed. Rebuild before running."));
        return;
    }
    QString workspace;
    if (!validateDeployTarget(&workspace)) return;
    QString error;
    DeployRequest request;
    request.workspaceDirectory = workspace;
    request.blueprintDirectory = m_v2CompileContext->directory;
    request.expectedDigest = digest;
    request.executablePath = executable;
    request.sourceDirectory = QDir(workspace).filePath(QStringLiteral("generated-project"));
    request.buildDirectory = m_runtime->buildDirectory();
    request.targetDirectory = target;
    request.qtKit = *kit;
    request.trustedMinGWCompiler = m_runtime->trustedMinGWCompiler();
    const QString tool = m_windeployqtEdit->text().trimmed();
    if (!tool.isEmpty())
        request.qtKit.windeployqtPath = QDir::fromNativeSeparators(tool);
    request.buildConfiguration = m_runtime->buildConfiguration().isEmpty()
        ? QStringLiteral("Release") : m_runtime->buildConfiguration();
    request.licenseNotice = BuildDeployService::defaultLicenseNotice();
    if (!m_deployService->start(request, &error)) {
        reportOutputIssue(m_deployTargetEdit, tr("Deployment failed: %1\n").arg(error));
        return;
    }
    appendBuildLog(tr("Deploying Qt runtime to %1...\n").arg(QDir::toNativeSeparators(request.targetDirectory)));
    updateModePermissions();
}

void MainWindow::invalidateBuild()
{
    ++m_buildEnvironmentRequestId;
    m_buildEnvironmentPreparing = false;
    m_runAfterBuild = false;
    m_pendingBuild.reset();
    m_failedBuild.reset();
    m_diagnoseBuild->hide();
    m_runtime->invalidate();
    m_runAction->setEnabled(false);
    if (m_deployProjectButton) m_deployProjectButton->setEnabled(false);
    m_lastBuildDirectory.clear();
    m_openBuildFolder->hide();
}

void MainWindow::runApplication()
{
    const QString executable = m_runtime->executablePath();
    if (!m_runAction->isEnabled() || !canUseV2BuildExport() || executable.isEmpty()) return;
    const quint64 epoch = m_projectEpoch;
    const quint64 docEpoch = m_v2DocumentEpoch;
    const quint64 semanticEpoch = m_v2SemanticEpoch;
    const QByteArray digest = m_runtime->executableDigest();
    QMessageBox confirmation(QMessageBox::Question, tr("Run generated application"),
        tr("Run this program with your account permissions? Only run code you trust.\n\n%1")
            .arg(QDir::toNativeSeparators(executable)),
        QMessageBox::Yes | QMessageBox::Cancel, this);
    confirmation.setTextFormat(Qt::PlainText);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    if (confirmation.exec() != QMessageBox::Yes || !m_runAction->isEnabled()
        || !canUseV2BuildExport() || epoch != m_projectEpoch || docEpoch != m_v2DocumentEpoch
        || semanticEpoch != m_v2SemanticEpoch || executable != m_runtime->executablePath()
        || digest != m_runtime->executableDigest()) return;
    const auto &compiled = *m_v2CompileContext;
    QString error;
    const auto workspace = m_workspacePathEdit->text();
    showBuildOutput();
    if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &error)
        || !verifyV2GeneratedWorkspace(workspace, compiled.document, &error)
        || !m_runtime->start(&error)) {
        invalidateBuild();
        appendBuildLog(tr("Run unavailable: %1\n").arg(error));
    } else {
        appendBuildLog(tr("Starting %1\n").arg(executable));
    }
    updateModePermissions();
}

void MainWindow::prepareOutputFolders()
{
    const auto epoch = m_projectEpoch;
    const auto parent = QFileDialog::getExistingDirectory(this,
        tr("Choose a parent for a new workspace, build and export folder"),
        QFileInfo(m_v2Directory).absolutePath());
    if (!parent.isEmpty() && epoch == m_projectEpoch) createOutputFolders(parent);
}

bool MainWindow::createOutputFolders(const QString &parentDirectory)
{
    if (!m_prepareOutputAction->isEnabled() || !canUseV2BuildExport() || parentDirectory.isEmpty())
        return false;
    QString error;
    const auto active = m_workspaceBrowser->workspacePath();
    QStringList outputs{active, m_buildDirectoryEdit->text(), m_exportTargetEdit->text()};
    if (m_deployTargetEdit) outputs.append(m_deployTargetEdit->text());
    outputs.append(m_workspacePathEdit->text());
    if (!EditorExample::checkOutputParentDirectory(parentDirectory, &error, outputs)) {
        m_v2View->setOperationStatus(error);
        return false;
    }
    ProjectPaths folder;
    const QDir root(QDir(parentDirectory).filePath("QtBlueprint-output-" + QUuid::createUuid().toString(QUuid::Id128)));
    if (!folder.makeDirectory(root.absolutePath()) || !folder.makeDirectory(root.filePath("workspace"))
        || !folder.makeDirectory(root.filePath("build")) || !folder.makeDirectory(root.filePath("export"))) {
        m_v2View->setOperationStatus(tr("Cannot create output folders. Choose a writable directory."));
        return false;
    }
    const auto workspace = root.filePath("workspace");
    const auto epoch = m_projectEpoch;
    if (!m_workspaceBrowser->setWorkspacePath(workspace) || epoch != m_projectEpoch) return false;
    folder.release();
    m_workspacePathEdit->setText(workspace);
    m_buildDirectoryEdit->setText(root.filePath("build"));
    m_exportTargetEdit->setText(root.filePath("export"));
    showBuildOutput();
    m_v2View->setOperationStatus(tr("Output folders ready. Open the generation plan to choose modules."));
    return true;
}

void MainWindow::exportProject()
{
    const bool inV2 = m_v2Mode;
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    if (!prepareWorkspaceOperation()) return;
    const QString workspace = m_workspacePathEdit->text();
    if (inV2 && m_exportTargetEdit->text().isEmpty()) {
        const auto selected = QFileDialog::getExistingDirectory(this, tr("Empty export directory"));
        if (selected.isEmpty() || epoch != m_projectEpoch) return;
        if (workspace != m_workspacePathEdit->text()) return;
        m_exportTargetEdit->setText(selected);
    }
    const QString exportTarget = m_exportTargetEdit->text();
    if (exportTarget.isEmpty()) {
        const auto hint = tr("Choose an existing empty folder as the export directory.");
        reportOutputIssue(m_exportTargetEdit, tr("Export failed: %1\n").arg(hint));
        return;
    }
    if (inV2) {
        if (!m_v2Mode || m_projectEpoch != epoch || m_v2DocumentEpoch != v2DocEpoch
            || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())
            return;
        if (!validateOutputDirectories(m_exportTargetEdit)) return;
    }
    if (m_v2Mode != inV2 || m_projectEpoch != epoch
        || (inV2 && (m_v2DocumentEpoch != v2DocEpoch || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())))
        return;
    // A running build keeps its original destination even if the form has been edited.
    if (outputFoldersOverlap(m_buildService->activeBuildDirectory(), exportTarget)) {
        reportOutputIssue(m_exportTargetEdit, tr("Export failed: %1\n").arg(
            tr("Choose an export folder outside the active build directory.")));
        return;
    }
    if (m_deployService && outputFoldersOverlap(m_deployService->activeTargetDirectory(), exportTarget)) {
        reportOutputIssue(m_exportTargetEdit, tr("Export failed: %1\n").arg(
            tr("Choose an export folder outside the active deployment directory.")));
        return;
    }
    if (m_exportInFlight || m_buildEnvironmentPreparing || m_detectInFlight
        || (m_deployService && m_deployService->isRunning())) return;
    struct ExportResult {
        bool success = false;
        bool diskChanged = false;
        QString error;
        QString identity;
        ProjectExporter::InvalidPath invalid = ProjectExporter::InvalidPath::None;
    };
    const auto result = std::make_shared<ExportResult>();
    // Snapshot the inputs. Neither widgets nor the live document belong to this worker.
    auto *worker = QThread::create([workspace, exportTarget, result,
                                    context = inV2 ? m_v2CompileContext : std::nullopt] {
        if (context) {
            if (!verifyV2DiskBlueprintUnchanged(context->directory, context->sourceText,
                                                context->sourceSha256, &result->error)) {
                result->diskChanged = true;
                return;
            }
            if (!verifyV2GeneratedWorkspace(workspace, context->document, &result->error)) {
                result->invalid = ProjectExporter::InvalidPath::Workspace;
                return;
            }
        }
        result->success = ProjectExporter::exportProject(workspace, exportTarget, &result->error, &result->invalid);
        if (result->success)
            result->identity = WorkspaceFilePolicy::entryIdentity(QDir::cleanPath(exportTarget));
    });
    trackBackgroundThread(worker);
    connect(worker, &QThread::finished, this, [this, result, workspace, exportTarget, epoch,
                                              inV2, v2DocEpoch, v2Semantic] {
        m_exportInFlight = false;
        const bool sameDocument = m_projectEpoch == epoch && m_v2Mode == inV2
            && (!inV2 || (m_v2DocumentEpoch == v2DocEpoch && m_v2SemanticEpoch == v2Semantic));
        const bool current = sameDocument && m_exportTargetEdit->text() == exportTarget
            && m_workspacePathEdit->text() == workspace;
        if (sameDocument && result->diskChanged)
            invalidateV2GenerationContext(result->error, true, true);
        if (current) {
            const auto message = result->success ? tr("Export finished successfully.\n")
                                                 : tr("Export failed: %1\n").arg(result->error);
            if (result->success) {
                m_lastExportIdentity = result->identity;
                m_openExportFolder->setVisible(!m_lastExportIdentity.isEmpty());
            } else {
                showBuildOutput();
                m_advancedBuild->setChecked(true);
                if (result->invalid != ProjectExporter::InvalidPath::None)
                    focusOutputField(result->invalid == ProjectExporter::InvalidPath::Target
                                         ? m_exportTargetEdit : m_workspacePathEdit);
            }
            if (inV2 && !result->diskChanged)
                m_v2View->setOperationStatus({});
            appendBuildLog(message);
            statusBar()->showMessage(message.trimmed());
        } else if (statusBar()->currentMessage() == tr("Exporting project...")) {
            statusBar()->clearMessage();
        }
        updateModePermissions();
        emit exportFinished(result->success);
    }, Qt::QueuedConnection);
    m_exportInFlight = true;
    clearCompletedExport();
    updateModePermissions();
    statusBar()->showMessage(tr("Exporting project..."));
    worker->start();
}

void MainWindow::resetWindowLayout()
{
    if (!m_workspaceBrowser->requestCanDiscardChanges()) return;
    const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
    m_workbench->resetLayout();
    m_workspaceDock->hide();
    m_workspaceDock->setFloating(false);
    removeDockWidget(m_workspaceDock);
    addDockWidget(Qt::BottomDockWidgetArea, m_workspaceDock, Qt::Vertical);
    m_workspaceDock->hide();
    m_buildDock->setFloating(false);
    removeDockWidget(m_buildDock);
    addDockWidget(Qt::BottomDockWidgetArea, m_buildDock);
    m_buildDock->setVisible(!m_v2Mode || canUseV2BuildExport());
    resizeDocks({m_buildDock}, {260}, Qt::Vertical);
    resetOutputLayout();
    updateGenerationProgressUi();
}

namespace {

bool isTextInputWidget(const QWidget *widget)
{
    for (const QWidget *w = widget; w; w = w->parentWidget()) {
        if (qobject_cast<const QLineEdit *>(w)
            || qobject_cast<const QPlainTextEdit *>(w)
            || qobject_cast<const QTextEdit *>(w)
            || qobject_cast<const QAbstractSpinBox *>(w)) {
            return true;
        }
        if (const auto *combo = qobject_cast<const QComboBox *>(w)) {
            if (combo->isEditable()) {
                return true;
            }
        }
        if (w->isWindow()) {
            break;
        }
    }
    return false;
}

bool isUndoOrRedoShortcut(const QKeyEvent *event)
{
    if (!event) {
        return false;
    }
    if (event->matches(QKeySequence::Undo) || event->matches(QKeySequence::Redo)) {
        return true;
    }
    const Qt::KeyboardModifiers mods = event->modifiers()
        & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    return (mods == (Qt::ControlModifier | Qt::ShiftModifier) && event->key() == Qt::Key_Z)
        || (mods == Qt::ControlModifier && (event->key() == Qt::Key_Z || event->key() == Qt::Key_Y));
}

} // namespace

bool MainWindow::isEditableTextInputFocused() const
{
    QWidget *focused = QApplication::focusWidget();
    if (!focused || focused->window() != this) {
        focused = focusWidget();
    }
    return focused && focused->window() == this && isTextInputWidget(focused);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == this && event->type() == QEvent::ShortcutOverride) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (isUndoOrRedoShortcut(keyEvent) && isEditableTextInputFocused()) {
            event->accept();
            return true;
        }
    }
    if (watched == this && event->type() == QEvent::WindowDeactivate) {
        QMetaObject::invokeMethod(this, [this] { finishAbortedWorkspaceOperationClick(); },
                                  Qt::QueuedConnection);
    }
    if (watched == m_buildProjectButton
        || watched == m_browseWorkspaceButton
        || watched == m_blueprintToolbar->widgetForAction(m_toolbarBuildAction)
        || watched == m_exportProjectButton
        || watched == m_blueprintToolbar->widgetForAction(m_toolbarExportAction)) {
        if (event->type() == QEvent::MouseButtonPress
            && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            m_workspaceOperationMousePressPending = true;
        } else if (event->type() == QEvent::MouseButtonRelease
                   && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            QMetaObject::invokeMethod(this, [this] { finishAbortedWorkspaceOperationClick(); },
                                      Qt::QueuedConnection);
        } else if (event->type() == QEvent::UngrabMouse) {
            QMetaObject::invokeMethod(this, [this] { finishAbortedWorkspaceOperationClick(); },
                                      Qt::QueuedConnection);
        }
    }
    if (watched == m_workspaceDock && event->type() == QEvent::Close
        && !m_workspaceBrowser->requestCanDiscardChanges()) {
        static_cast<QCloseEvent *>(event)->ignore();
        return true;
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::appendBuildLog(const QString &text)
{
    // Let users read or copy earlier lines while the process keeps writing.
    auto *scroll = m_buildLog->verticalScrollBar();
    const bool follow = scroll->value() == scroll->maximum() && !m_buildLog->textCursor().hasSelection();
    QTextCursor tail(m_buildLog->document());
    tail.movePosition(QTextCursor::End);
    tail.insertText(text);
    if (follow) scroll->setValue(scroll->maximum());
}
