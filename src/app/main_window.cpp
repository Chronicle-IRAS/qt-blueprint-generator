#include "app/main_window.h"
#include "app/workspace_browser_widget.h"
#include "app/blueprint_v2_layout.h"
#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "app/blueprint_v2_view.h"
#include "app/blueprint_v2_edit_dialog.h"
#include "ui/node_type_display.h"
#include "ui/theme.h"

#include "app/ai_settings_dialog.h"
#include "app/candidate_review_dialog.h"
#include "app/validation_diagnostics_dialog.h"
#include "blueprint/blueprint_project_store.h"
#include "blueprint/blueprint_serializer.h"
#include <QUuid>

#include "editor/blueprint_scene.h"
#include "editor/edge_item.h"
#include "editor/node_item.h"
#include "editor/node_properties_editor.h"
#include "generation/blueprint_v2_runtime.h"
#include "generation/workspace_io.h"
#include "workspace/build_service.h"
#include "app/external_code_dialog.h"
#include "workspace/project_exporter.h"
#include "workspace/workspace_file_policy.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QFileInfo>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSet>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QStringDecoder>
#include <QTimer>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSettings>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTextCursor>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

BlueprintDocument blankBlueprint()
{
    BlueprintDocument document;
    document.projectId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    document.projectName = QStringLiteral("BlueprintProject");
    document.target = QStringLiteral("qt6-widgets-cpp17-cmake");
    return document;
}

QString normalizedProjectDirectory(const QString &directory)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(directory));
}

bool sameProjectDirectory(const QString &first, const QString &second)
{
#ifdef Q_OS_WIN
    return first.compare(second, Qt::CaseInsensitive) == 0;
#else
    return first == second;
#endif
}

#ifdef Q_OS_WIN
QString windowsFinalPath(const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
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
    const QString native = QDir::toNativeSeparators(path);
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
    if (path.isEmpty() || !QDir::isAbsolutePath(path)) {
        if (error) *error = MainWindow::tr("%1 must be an absolute directory path.").arg(roleLabel);
        return false;
    }
    const QString requested = QDir::cleanPath(QDir::fromNativeSeparators(path));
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

bool validateV2OutputPath(const QString &candidatePath,
                          bool mustExist,
                          const QString &blueprintDir,
                          const QString &canonicalBlueprintDir,
                          const QString &roleLabel,
                          QString *error)
{
    if (!isSafeAbsoluteDirectory(candidatePath, mustExist, roleLabel, error))
        return false;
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
                    *error = MainWindow::tr("%1 must be disjoint from the Blueprint v2 project directory.")
                                 .arg(roleLabel);
                }
                return false;
            }
        }
        if (overlapsByFileIdentity(cleanCandidate, bp)
            || (!canonicalCandidate.isEmpty() && overlapsByFileIdentity(canonicalCandidate, bp))) {
            if (error) {
                *error = MainWindow::tr("%1 must be disjoint from the Blueprint v2 project directory.")
                             .arg(roleLabel);
            }
            return false;
        }
    }
    return true;
}

bool verifyV2GeneratedWorkspace(const QString &workspace, BlueprintDocument document, QString *error)
{
    QJsonObject manifest;
    if (!WorkspaceIo::loadManifest(workspace, manifest, error))
        return false;

    const QString snapshotPath = QStringLiteral("src/contracts/source-blueprint.json");
    std::optional<QByteArray> snapshot;
    if (!WorkspaceIo::read(workspace, QStringLiteral("generated-project/") + snapshotPath, snapshot, error))
        return false;

    // The scaffolder orders the native source snapshot by node and edge ID.
    std::sort(document.nodes.begin(), document.nodes.end(), [](const BlueprintNode &a, const BlueprintNode &b) { return a.id < b.id; });
    std::sort(document.edges.begin(), document.edges.end(), [](const BlueprintEdge &a, const BlueprintEdge &b) { return a.id < b.id; });
    const auto source = BlueprintSerializer::toJson(document);
    const auto digest = WorkspaceIo::sha256(source);
    if (manifest.value("version") != 2 || !snapshot || *snapshot != source
        || manifest.value("blueprintSha256").toString() != digest
        || manifest.value("protectedFiles").toObject().value(snapshotPath).toString() != digest) {
        return WorkspaceIo::fail(error, MainWindow::tr("Generated workspace does not match this Blueprint v2. Generate in a matching workspace first."));
    }
    return true;
}

QString sortedBlueprintSha256(BlueprintDocument document)
{
    std::sort(document.nodes.begin(), document.nodes.end(),
              [](const BlueprintNode &a, const BlueprintNode &b) { return a.id < b.id; });
    std::sort(document.edges.begin(), document.edges.end(),
              [](const BlueprintEdge &a, const BlueprintEdge &b) { return a.id < b.id; });
    return WorkspaceIo::sha256(BlueprintSerializer::toJson(document));
}

QString schema1ReviewSourceIdentity(const BlueprintDocument &document)
{
    return QStringLiteral("schema1:") + sortedBlueprintSha256(document);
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
        if (error) *error = MainWindow::tr("Blueprint v2 baseline is unavailable; explicitly reload before generating.");
        return false;
    }
    const QString filePath = QDir(directory).filePath(QStringLiteral("blueprint.json"));
    const QFileInfo info(filePath);
    bool link = info.isSymbolicLink();
#ifdef Q_OS_WIN
    link = link || windowsIsReparsePoint(filePath);
#endif
    constexpr qsizetype SourceLimit = 8 * 1024 * 1024;
    if (!info.exists() || !info.isFile() || link || info.size() > SourceLimit) {
        if (error) *error = MainWindow::tr("Blueprint v2 changed on disk or is unavailable. Explicitly reload before generating.");
        return false;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = MainWindow::tr("Cannot read Blueprint v2 from disk. Explicitly reload before generating.");
        return false;
    }
    const QByteArray bytes = file.read(SourceLimit + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > SourceLimit
        || bytes.startsWith(QByteArray::fromHex("efbbbf"))) {
        if (error) *error = MainWindow::tr("Blueprint v2 changed on disk or has invalid encoding. Explicitly reload before generating.");
        return false;
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString decoded = decoder.decode(bytes);
    if (decoder.hasError() || WorkspaceIo::sha256(bytes) != expectedSha256 || decoded != expectedSourceText) {
        if (error) *error = MainWindow::tr("Blueprint v2 changed on disk since it was loaded. Explicitly reload before generating.");
        return false;
    }
    return true;
}

QString nodeTypeActionObjectName(NodeType type)
{
    switch (type) {
    case NodeType::Start:
        return QStringLiteral("addStartNodeAction");
    case NodeType::End:
        return QStringLiteral("addEndNodeAction");
    case NodeType::UiPage:
        return QStringLiteral("addUIPageNodeAction");
    case NodeType::LogicModule:
        return QStringLiteral("addLogicModuleNodeAction");
    case NodeType::Decision:
        return QStringLiteral("addDecisionNodeAction");
    case NodeType::ExternalCode:
        return QStringLiteral("addExternalCodeNodeAction");
    }
    return {};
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

// Single source for the add-node entries of the toolbar menu and the canvas context menu.
const QVector<NodeType> &blueprintNodeTypes()
{
    static const QVector<NodeType> types{
        NodeType::Start,
        NodeType::End,
        NodeType::UiPage,
        NodeType::LogicModule,
        NodeType::Decision,
        NodeType::ExternalCode,
    };
    return types;
}

constexpr qreal MinZoom = 0.25;
constexpr qreal MaxZoom = 3.0;

constexpr qreal clampZoom(qreal zoom)
{
    return std::clamp(zoom, MinZoom, MaxZoom);
}

// Fitting a single node would otherwise zoom far closer than the wheel allows.
void clampViewZoom(QGraphicsView *view)
{
    const qreal zoom = view->transform().m11();
    const qreal clamped = clampZoom(zoom);
    if (!qFuzzyCompare(clamped, zoom)) {
        view->scale(clamped / zoom, clamped / zoom);
    }
}

// Fits every node instead of scene()->itemsBoundingRect(), so one far away edge or label
// cannot shrink the whole blueprint into a corner.
void fitViewToNodeItems(QGraphicsView *view)
{
    QRectF bounds;
    for (QGraphicsItem *item : view->scene()->items()) {
        if (!dynamic_cast<NodeItem *>(item)) {
            continue;
        }
        bounds = bounds.isNull() ? item->sceneBoundingRect() : bounds.united(item->sceneBoundingRect());
    }
    if (bounds.isNull()) {
        return;
    }
    constexpr qreal Margin = 24.0;
    view->fitInView(bounds.adjusted(-Margin, -Margin, Margin, Margin), Qt::KeepAspectRatio);
    clampViewZoom(view);
}

void resetCanvasView(QGraphicsView *view)
{
    view->resetTransform();
    view->centerOn(view->scene()->sceneRect().center());
}

class NodeEditDialog final : public QDialog
{
public:
    explicit NodeEditDialog(const BlueprintNode &node, QWidget *parent = nullptr)
        : QDialog(parent)
        , m_node(node)
    {
        setObjectName(QStringLiteral("nodeEditDialog"));
        setWindowTitle(MainWindow::tr("Edit node"));
        resize(560, 680);

        auto *layout = new QVBoxLayout(this);
        m_editor = new NodePropertiesEditor(QStringLiteral("direct"), this);
        m_editor->setNode(node);
        auto *scrollArea = new QScrollArea(this);
        scrollArea->setObjectName(QStringLiteral("directNodePropertiesScrollArea"));
        scrollArea->setWidgetResizable(true);
        scrollArea->setWidget(m_editor);
        layout->addWidget(scrollArea);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel,
                                             Qt::Horizontal, this);
        auto *saveButton = buttons->button(QDialogButtonBox::Save);
        saveButton->setObjectName(QStringLiteral("saveNodeEditButton"));
        saveButton->setText(MainWindow::tr("Save"));
        auto *cancelButton = buttons->button(QDialogButtonBox::Cancel);
        cancelButton->setObjectName(QStringLiteral("cancelNodeEditButton"));
        cancelButton->setText(MainWindow::tr("Cancel"));
        layout->addWidget(buttons);

        connect(buttons, &QDialogButtonBox::accepted, this, [this] {
            BlueprintNode updated = m_node;
            m_editor->applyTo(&updated);
            m_node = updated;
            accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    const BlueprintNode &node() const
    {
        return m_node;
    }

private:
    BlueprintNode m_node;
    NodePropertiesEditor *m_editor = nullptr;
};

class BlueprintView final : public QGraphicsView
{
public:
    explicit BlueprintView(QGraphicsScene *scene, QWidget *parent = nullptr)
        : QGraphicsView(scene, parent)
    {
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        endPan();
        // Dragging the empty canvas pans the view. Nodes, edges and their ports keep their
        // own gestures, and holding a selection modifier keeps Qt's rubber band.
        if (event->button() == Qt::LeftButton && !rubberBandRequested(event)
            && isEmptyCanvas(event->position().toPoint())) {
            m_panArmed = true;
            m_panAnchor = event->position().toPoint();
            viewport()->setCursor(Qt::ClosedHandCursor);
            // The press still has to reach the scene, so a click keeps clearing the selection
            // and focusing the canvas, but Qt must not arm its rubber band for this drag.
            const DragMode mode = dragMode();
            setDragMode(NoDrag);
            QGraphicsView::mousePressEvent(event);
            setDragMode(mode);
            return;
        }
        QGraphicsView::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_panArmed || !event->buttons().testFlag(Qt::LeftButton)) {
            // A release that never reached us must not leave the view panning.
            endPan();
            QGraphicsView::mouseMoveEvent(event);
            return;
        }
        const QPoint position = event->position().toPoint();
        if (!m_panStarted
            && (position - m_panAnchor).manhattanLength() < QApplication::startDragDistance()) {
            event->accept();
            return;
        }
        m_panStarted = true;
        const QPoint delta = position - m_panAnchor;
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        m_panAnchor = position;
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        endPan();
        QGraphicsView::mouseReleaseEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (event->angleDelta().y() == 0) {
            QGraphicsView::wheelEvent(event);
            return;
        }
        const qreal factor = event->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
        const qreal current = transform().m11();
        const qreal target = clampZoom(current * factor);
        const QPoint cursor = event->position().toPoint();
        const QPointF anchoredScenePoint = mapToScene(cursor);
        if (!qFuzzyCompare(current, target)) {
            // The view transform is a plain scale: panning moves the scroll bars, so replacing
            // the matrix keeps the zoom exactly at the requested value inside the limits.
            setTransform(QTransform::fromScale(target, target));
        }
        // Zooming keeps the scene point under the cursor under the cursor. Qt's AnchorUnderMouse
        // follows the global cursor instead of this event, and is unreliable while panning.
        const QPoint drift = mapFromScene(anchoredScenePoint) - cursor;
        if (!drift.isNull()) {
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() + drift.x());
            verticalScrollBar()->setValue(verticalScrollBar()->value() + drift.y());
        }
        if (m_panStarted) {
            // The next pan sample starts where the cursor is now, or the zoom would show up as
            // a jump on the next mouse move.
            m_panAnchor = cursor;
        }
        event->accept();
    }

private:
    static bool rubberBandRequested(QMouseEvent *event)
    {
        return (event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) != 0;
    }

    // Only the empty canvas pans: a press on a node, an edge (including the widened hit shape)
    // or any other item belongs to that item.
    bool isEmptyCanvas(const QPoint &viewportPosition) const
    {
        return scene() && !scene()->itemAt(mapToScene(viewportPosition), transform());
    }

    void endPan()
    {
        const bool wasPanning = m_panArmed || m_panStarted;
        m_panArmed = false;
        m_panStarted = false;
        if (wasPanning) {
            viewport()->unsetCursor();
        }
    }

    QPoint m_panAnchor;
    bool m_panArmed = false;
    bool m_panStarted = false;
};

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : MainWindow(GenerationController::ClientFactory{}, parent)
{
}

MainWindow::MainWindow(GenerationController::ClientFactory factory, QWidget *parent)
    : QMainWindow(parent)
{
    m_document = blankBlueprint();
    setWindowTitle(tr("Blueprint Editor"));
    resize(1100, 700);

    m_scene = new BlueprintScene(&m_document, this);
    m_view = new BlueprintView(m_scene, this);
    m_view->setDragMode(QGraphicsView::RubberBandDrag);
    m_view->setRenderHint(QPainter::Antialiasing);
    m_view->setViewportUpdateMode(QGraphicsView::BoundingRectViewportUpdate);
    m_canvasStack = new QStackedWidget(this);
    m_canvasStack->addWidget(m_view);
    m_v2View = new BlueprintV2View(this); m_canvasStack->addWidget(m_v2View);
    setCentralWidget(m_canvasStack);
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
    connect(m_v2View,&BlueprintV2View::editRequested,this,&MainWindow::editV2Values);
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
    connect(m_v2View,&BlueprintV2View::layoutChanged,this,[this]{
        if (!m_v2Mode || m_suppressV2LayoutDirty) return;
        m_v2LayoutDirty = true;
        ++m_v2InteractionEpoch;
        if (m_v2LayoutNotice == V2LayoutNotice::Saved) {
            m_v2LayoutNotice = V2LayoutNotice::None;
            m_v2LayoutErrorDetail.clear();
        }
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
    m_newProjectAction = addFileAction(tr("New"), QStringLiteral("newProjectAction"), QKeySequence::New);
    m_openProjectAction = addFileAction(tr("Open..."), QStringLiteral("openProjectAction"), QKeySequence::Open);
    m_newV2Action = m_fileMenu->addAction(tr("New Blueprint v2...")); m_newV2Action->setObjectName(QStringLiteral("newV2ProjectAction"));
    m_openV2Action = m_fileMenu->addAction(tr("Open Blueprint v2...")); m_openV2Action->setObjectName("openV2ProjectAction");
    m_saveV2LayoutAction = m_fileMenu->addAction(tr("Save Blueprint v2 layout")); m_saveV2LayoutAction->setObjectName(QStringLiteral("saveV2LayoutAction")); m_saveV2LayoutAction->setEnabled(false);
    m_exitV2Action = m_fileMenu->addAction(tr("Return to Schema 1 project")); m_exitV2Action->setObjectName("exitV2ModeAction"); m_exitV2Action->setEnabled(false);
    connect(m_newV2Action, &QAction::triggered, this, &MainWindow::chooseNewV2Project);
    connect(m_openV2Action, &QAction::triggered, this, &MainWindow::chooseOpenV2Project);
    connect(m_saveV2LayoutAction, &QAction::triggered, this, [this] { saveV2Layout(); });
    connect(m_exitV2Action, &QAction::triggered, this, &MainWindow::exitV2Mode);
    m_fileMenu->addSeparator();
    m_saveProjectAction = addFileAction(tr("Save"), QStringLiteral("saveProjectAction"), QKeySequence::Save);
    m_saveProjectAsAction = addFileAction(tr("Save As..."), QStringLiteral("saveProjectAsAction"), QKeySequence::SaveAs);
    connect(m_newProjectAction, &QAction::triggered, this, [this] { newProject(); });
    connect(m_openProjectAction, &QAction::triggered, this, &MainWindow::chooseOpenProjectDirectory);
    connect(m_saveProjectAction, &QAction::triggered, this, [this] { saveProject(); });
    connect(m_saveProjectAsAction, &QAction::triggered, this, [this] { chooseSaveProjectDirectory(); });

    m_blueprintToolbar = addToolBar(tr("Blueprint"));
    m_blueprintToolbar->setObjectName(QStringLiteral("blueprintToolbar"));
    m_addNodeButton = new QToolButton(m_blueprintToolbar);
    m_addNodeButton->setObjectName(QStringLiteral("addNodeButton"));
    m_addNodeButton->setText(tr("Add node"));
    m_addNodeButton->setPopupMode(QToolButton::InstantPopup);
    m_addNodeMenu = new QMenu(m_addNodeButton);
    for (const NodeType type : blueprintNodeTypes()) {
        QAction *action = m_addNodeMenu->addAction(nodeTypeDisplayName(type));
        action->setObjectName(nodeTypeActionObjectName(type));
        m_addNodeActions.append({type, action});
        connect(action, &QAction::triggered, this, [this, type] { addNodeOfType(type); });
    }
    m_addNodeButton->setMenu(m_addNodeMenu);
    m_blueprintToolbar->addWidget(m_addNodeButton);
    m_connectionLabelEdit = new QLineEdit(m_blueprintToolbar);
    m_connectionLabelEdit->setObjectName(QStringLiteral("connectionLabelEdit"));
    m_connectionLabelEdit->setPlaceholderText(tr("Edge label (optional)"));
    m_connectionLabelEdit->setToolTip(tr("Label for the next source-to-target connection"));
    m_connectionLabelEdit->setMaximumWidth(220);
    m_blueprintToolbar->addWidget(m_connectionLabelEdit);
    m_deleteAction = m_blueprintToolbar->addAction(tr("Delete"));
    m_deleteAction->setObjectName(QStringLiteral("deleteSelectionAction"));
    m_connectAction = m_blueprintToolbar->addAction(tr("Connect: choose source then target"));
    m_connectAction->setObjectName(QStringLiteral("beginConnectionAction"));
    m_cancelConnectionAction = new QAction(tr("Cancel connection"), this);
    m_cancelConnectionAction->setObjectName(QStringLiteral("cancelConnectionAction"));
    m_cancelConnectionAction->setShortcut(QKeySequence(Qt::Key_Escape));
    m_cancelConnectionAction->setShortcutContext(Qt::WindowShortcut);
    m_blueprintToolbar->addAction(m_cancelConnectionAction);
    m_blueprintToolbar->addSeparator();
    m_toolbarUndoAction = m_blueprintToolbar->addAction(tr("Undo"));
    m_toolbarUndoAction->setObjectName(QStringLiteral("toolbarUndoAction"));
    m_toolbarRedoAction = m_blueprintToolbar->addAction(tr("Redo"));
    m_toolbarRedoAction->setObjectName(QStringLiteral("toolbarRedoAction"));
    m_blueprintToolbar->addSeparator();
    m_toolbarBuildAction = m_blueprintToolbar->addAction(tr("Build"));
    m_toolbarBuildAction->setObjectName(QStringLiteral("toolbarBuildAction"));
    m_toolbarExportAction = m_blueprintToolbar->addAction(tr("Export"));
    m_toolbarExportAction->setObjectName(QStringLiteral("toolbarExportAction"));

    m_editMenu = menuBar()->addMenu(tr("Edit"));
    m_editMenu->setObjectName(QStringLiteral("editMenu"));
    m_menuUndoAction = m_editMenu->addAction(tr("Undo"));
    m_menuUndoAction->setObjectName(QStringLiteral("menuUndoAction"));
    m_menuRedoAction = m_editMenu->addAction(tr("Redo"));
    m_menuRedoAction->setObjectName(QStringLiteral("menuRedoAction"));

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

    // Canvas entries live in the canvas context menu only; the issue keeps the menu bar
    // and toolbar structure untouched.
    m_selectAllAction = new QAction(tr("Select All"), this);
    m_selectAllAction->setObjectName(QStringLiteral("selectAllCanvasAction"));
    connect(m_selectAllAction, &QAction::triggered, m_scene, &BlueprintScene::selectAllItems);
    m_fitViewAction = new QAction(tr("Fit View"), this);
    m_fitViewAction->setObjectName(QStringLiteral("fitCanvasViewAction"));
    connect(m_fitViewAction, &QAction::triggered, this, [this] { fitViewToNodeItems(m_view); });
    m_resetViewAction = new QAction(tr("Reset View"), this);
    m_resetViewAction->setObjectName(QStringLiteral("resetCanvasViewAction"));
    connect(m_resetViewAction, &QAction::triggered, this, [this] { resetCanvasView(m_view); });

    m_aiMenu = menuBar()->addMenu(tr("AI"));
    m_aiMenu->setObjectName(QStringLiteral("aiMenu"));
    m_aiSettingsAction = m_aiMenu->addAction(tr("AI Settings..."));
    m_aiSettingsAction->setObjectName(QStringLiteral("aiSettingsAction"));
    m_generateAction = m_aiMenu->addAction(tr("Generate runtime module"));
    m_generateAction->setObjectName(QStringLiteral("generateSelectedNodeAction"));
    m_generateLegacyAction = m_aiMenu->addAction(tr("Generate module only (legacy v1)"));
    m_generateLegacyAction->setObjectName(QStringLiteral("generateLegacyModuleAction"));
    m_cancelGenerationAction = m_aiMenu->addAction(tr("Cancel generation"));
    m_cancelGenerationAction->setObjectName(QStringLiteral("cancelGenerationAction"));
    m_resumeReviewAction = m_aiMenu->addAction(tr("Resume review"));
    m_resumeReviewAction->setObjectName(QStringLiteral("resumeReviewAction"));
    m_blueprintToolbar->addSeparator();
    m_blueprintToolbar->addAction(m_generateAction);
    m_blueprintToolbar->widgetForAction(m_generateAction)->setProperty("role", "primary");
    m_blueprintToolbar->addAction(m_cancelGenerationAction);
    m_blueprintToolbar->addAction(m_resumeReviewAction);
    m_generationStatus = new QLabel(this);
    m_generationStatus->setObjectName(QStringLiteral("generationStatus"));
    m_generationStatus->setTextFormat(Qt::PlainText);
    statusBar()->addPermanentWidget(m_generationStatus);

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

    m_propertiesDock = new QDockWidget(tr("Properties"), this);
    m_propertiesDock->setObjectName(QStringLiteral("propertiesDock"));
    auto *propertyWidget = new QWidget(m_propertiesDock);
    auto *propertyLayout = new QVBoxLayout(propertyWidget);
    m_nodePropertiesEditor = new NodePropertiesEditor(QStringLiteral("inspector"), propertyWidget);
    auto *propertyScrollArea = new QScrollArea(propertyWidget);
    propertyScrollArea->setObjectName(QStringLiteral("nodePropertiesScrollArea"));
    propertyScrollArea->setWidgetResizable(true);
    propertyScrollArea->setWidget(m_nodePropertiesEditor);
    propertyLayout->addWidget(propertyScrollArea);
    m_applyPropertiesButton = new QPushButton(tr("Apply"), propertyWidget);
    m_applyPropertiesButton->setObjectName(QStringLiteral("applyNodePropertiesButton"));
    m_applyPropertiesButton->setProperty("role", "primary");
    propertyLayout->addWidget(m_applyPropertiesButton);
    m_manageExternalCodeButton = new QPushButton(tr("Manage external code..."), propertyWidget);
    m_manageExternalCodeButton->setObjectName(QStringLiteral("manageExternalCodeButton"));
    propertyLayout->addWidget(m_manageExternalCodeButton);
    connect(m_manageExternalCodeButton, &QPushButton::clicked, this, &MainWindow::showExternalCodeManagement);
    m_propertiesDock->setWidget(propertyWidget);
    addDockWidget(Qt::RightDockWidgetArea, m_propertiesDock);

    m_buildDock = new QDockWidget(tr("Build and export"), this);
    m_buildDock->setObjectName(QStringLiteral("buildExportDock"));
    auto *buildWidget = new QWidget(m_buildDock);
    auto *buildLayout = new QVBoxLayout(buildWidget);
    m_buildForm = new QFormLayout;
    m_workspacePathEdit = new QLineEdit(QDir::currentPath(), buildWidget);
    m_workspacePathEdit->setObjectName(QStringLiteral("workspacePathEdit"));
    m_workspacePathEdit->setToolTip(tr("Workspace root containing generated-project"));
    m_workspacePathRow = new QWidget(buildWidget);
    auto *workspacePathLayout = new QHBoxLayout(m_workspacePathRow);
    workspacePathLayout->setContentsMargins(0, 0, 0, 0);
    workspacePathLayout->addWidget(m_workspacePathEdit);
    m_browseWorkspaceButton = new QPushButton(tr("Browse..."), m_workspacePathRow);
    m_browseWorkspaceButton->setObjectName(QStringLiteral("browseWorkspaceButton"));
    m_browseWorkspaceButton->setToolTip(tr("Choose an existing workspace directory"));
    workspacePathLayout->addWidget(m_browseWorkspaceButton);
    connect(m_browseWorkspaceButton, &QPushButton::clicked, this, &MainWindow::browseWorkspace);
    m_buildDirectoryEdit = new QLineEdit(QDir(QDir::currentPath()).filePath(QStringLiteral("build/generated-project")), buildWidget);
    m_buildDirectoryEdit->setObjectName(QStringLiteral("buildDirectoryEdit"));
    m_exportTargetEdit = new QLineEdit(buildWidget);
    m_exportTargetEdit->setObjectName(QStringLiteral("exportTargetEdit"));
    m_cmakeExecutableEdit = new QLineEdit(QStringLiteral("cmake"), buildWidget);
    m_cmakeExecutableEdit->setObjectName(QStringLiteral("cmakeExecutableEdit"));
    m_configureArgumentsEdit = new QLineEdit(buildWidget);
    m_configureArgumentsEdit->setObjectName(QStringLiteral("cmakeConfigureArgumentsEdit"));
    m_configureArgumentsEdit->setPlaceholderText(tr("For example: -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.x/mingw_64"));
    m_buildForm->addRow(tr("Workspace root"), m_workspacePathRow);
    m_buildForm->addRow(tr("Build directory"), m_buildDirectoryEdit);
    m_buildForm->addRow(tr("Empty export directory"), m_exportTargetEdit);
    m_buildForm->addRow(tr("CMake executable"), m_cmakeExecutableEdit);
    m_buildForm->addRow(tr("Configure arguments"), m_configureArgumentsEdit);
    auto *buildFormContents = new QWidget(buildWidget);
    m_buildForm->setContentsMargins(EditorTheme::SpaceSmall, EditorTheme::SpaceSmall,
                                   EditorTheme::SpaceSmall, EditorTheme::SpaceSmall);
    m_buildForm->setSpacing(EditorTheme::SpaceMedium);
    m_buildForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    buildFormContents->setLayout(m_buildForm);
    auto *buildFormScroll = new QScrollArea(buildWidget);
    buildFormScroll->setObjectName(QStringLiteral("buildFormScrollArea"));
    buildFormScroll->setWidgetResizable(true);
    buildFormScroll->setFrameShape(QFrame::NoFrame);
    buildFormScroll->setMaximumHeight(112);
    buildFormScroll->setWidget(buildFormContents);
    buildLayout->setSpacing(EditorTheme::SpaceMedium);
    buildLayout->addWidget(buildFormScroll);
    auto *buttons = new QHBoxLayout;
    m_buildProjectButton = new QPushButton(tr("Build"), buildWidget);
    m_buildProjectButton->setObjectName(QStringLiteral("buildProjectButton"));
    m_buildProjectButton->setProperty("role", "primary");
    m_exportProjectButton = new QPushButton(tr("Export"), buildWidget);
    m_exportProjectButton->setObjectName(QStringLiteral("exportProjectButton"));
    buttons->addWidget(m_buildProjectButton);
    buttons->addWidget(m_exportProjectButton);
    buttons->addStretch();
    buildLayout->addLayout(buttons);
    m_buildLog = new QPlainTextEdit(buildWidget);
    m_buildLog->setObjectName(QStringLiteral("buildLog"));
    m_buildLog->setReadOnly(true);
    m_buildLog->setFont(EditorTheme::codeFont());
    m_buildLog->setPlaceholderText(tr("Configure, build, and export output appears here."));
    m_buildLog->setMaximumBlockCount(10000);
    buildLayout->addWidget(m_buildLog);
    m_buildDock->setWidget(buildWidget);
    addDockWidget(Qt::BottomDockWidgetArea, m_buildDock);
    resizeDocks({m_propertiesDock}, {340}, Qt::Horizontal);
    resizeDocks({m_buildDock}, {260}, Qt::Vertical);

    m_propertiesDockAction = m_propertiesDock->toggleViewAction();
    m_propertiesDockAction->setObjectName(QStringLiteral("propertiesDockAction"));
    m_buildDockAction = m_buildDock->toggleViewAction();
    m_buildDockAction->setObjectName(QStringLiteral("buildExportDockAction"));
    m_viewMenu->addAction(m_propertiesDockAction);
    m_viewMenu->addAction(m_buildDockAction);
    m_workspaceDock = new QDockWidget(tr("Workspace Editor"), this);
    m_workspaceDock->setObjectName(QStringLiteral("workspaceEditorDock"));
    m_workspaceBrowser = new WorkspaceBrowserWidget(m_workspaceDock);
    m_workspaceDock->setWidget(m_workspaceBrowser);
    m_workspaceDock->installEventFilter(this);
    addDockWidget(Qt::BottomDockWidgetArea, m_workspaceDock, Qt::Vertical);
    m_workspaceDock->hide();
    m_workspaceDockAction = m_viewMenu->addAction(tr("Workspace Editor"));
    m_workspaceDockAction->setObjectName(QStringLiteral("workspaceEditorAction"));
    m_workspaceDockAction->setCheckable(true);
    connect(m_workspaceDockAction, &QAction::triggered, this, [this](bool visible) {
        if (visible) {
            if (!m_workspaceBrowser->setWorkspacePath(m_workspacePathEdit->text().trimmed())) {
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
    m_viewMenu->addSeparator();
    m_resetLayoutAction = m_viewMenu->addAction(tr("Reset Layout"));
    m_resetLayoutAction->setObjectName(QStringLiteral("resetLayoutAction"));

    m_buildService = new BuildService(this);
    m_generationController = factory ? new GenerationController(std::move(factory), this)
                                     : new GenerationController(this);
    connect(m_generateAction, &QAction::triggered, this,
            [this] { startGeneration(ProjectScaffolder::Mode::LinearRuntime); });
    connect(m_generateLegacyAction, &QAction::triggered, this,
            [this] { startGeneration(ProjectScaffolder::Mode::ModulesOnly); });
    connect(m_cancelGenerationAction, &QAction::triggered,
            this, &MainWindow::cancelGeneration);
    connect(m_resumeReviewAction, &QAction::triggered,
            this, &MainWindow::resumeReview);
    connect(m_generationController, &GenerationController::stateChanged,
            this, [this](GenerationController::State state) {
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
        if (m_v2Mode) {
            if (!m_v2ActiveGeneration || batch.mode != ProjectScaffolder::Mode::LinearRuntime) {
                return;
            }
            const auto session = *m_v2ActiveGeneration;
            m_v2ActiveGeneration.reset();
            QString invalidReason;
            if (normalizedProjectDirectory(batch.workspace) != session.workspace) {
                invalidReason = tr("Blueprint v2 generation context became stale before review.");
            } else {
                verifyV2SessionContext(session, &invalidReason, /*invalidateOnFailure=*/false);
            }
            if (!invalidReason.isEmpty()) {
                invalidateV2GenerationContext(invalidReason, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
                return;
            }
            QString reviewError;
            auto reviewSession = ReviewStore::openInitial(
                batch.workspace, batch.generationId, batch.result,
                v2ReviewSourceIdentity(session.sourceSha256, session.documentSha256,
                                       session.coreIrSha256, session.unitIrSha256),
                &reviewError);
            if (!reviewSession) {
                const QString message = tr("Cannot open review session: %1").arg(reviewError);
                m_v2LastGenerationError = message;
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
            return;
        }
        QString reviewError;
        auto reviewSession = ReviewStore::openInitial(
            batch.workspace, batch.generationId, batch.result,
            schema1ReviewSourceIdentity(m_generationSnapshot), &reviewError);
        if (!reviewSession) {
            const QString message = tr("Cannot open review session: %1").arg(reviewError);
            statusBar()->showMessage(message);
            updateGenerationUi();
            m_generationStatus->setText(message);
            return;
        }
        openReviewDialog(m_generationSnapshot, batch.workspace, batch.mode,
                         std::move(*reviewSession), std::nullopt);
    });
    connect(m_generationController, &GenerationController::candidateRegenerated, this,
            [this](const CandidateBatch &batch) {
        const bool wasRegenerating = m_reviewRegenerating;
        m_reviewRegenerating = false;
        if (!wasRegenerating || !m_reviewDialog) {
            updateGenerationUi();
            return;
        }
        if (m_v2Mode) {
            if (!m_v2ReviewContext || batch.mode != ProjectScaffolder::Mode::LinearRuntime) {
                updateGenerationUi();
                return;
            }
            QString invalidReason;
            if (normalizedProjectDirectory(batch.workspace) != m_v2ReviewContext->workspace) {
                invalidReason = tr("Blueprint v2 generation context became stale before review.");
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
        }
        m_reviewDialog->handleRegenerationSucceeded(batch);
        updateGenerationUi();
    });
    connect(m_workspacePathEdit, &QLineEdit::textChanged,
            this, &MainWindow::invalidateGenerationContext);
    connect(m_workspacePathEdit, &QLineEdit::textChanged,
            this, &MainWindow::invalidateExternalCodeContext);

    connect(m_deleteAction, &QAction::triggered, this, [this] { if (!m_v2Mode) m_scene->deleteSelectedItems(); });
    connect(m_connectAction, &QAction::triggered, this, [this] {
        if (m_v2Mode) return;
        m_scene->beginConnection(m_connectionLabelEdit->text());
        statusBar()->showMessage(tr("Choose source node, then target node"));
    });
    connect(m_connectionLabelEdit, &QLineEdit::textChanged,
            m_scene, &BlueprintScene::setDragConnectionLabel);
    m_scene->setDragConnectionLabel(m_connectionLabelEdit->text());
    connect(m_cancelConnectionAction, &QAction::triggered, this, [this] { cancelConnection(); });
    for (QAction *action : {m_toolbarUndoAction, m_menuUndoAction}) {
        connect(action, &QAction::triggered, this, [this] {
            if (m_v2Mode) undoV2();
            else m_scene->undoStack()->undo();
        });
        action->setEnabled(m_scene->undoStack()->canUndo());
    }
    for (QAction *action : {m_toolbarRedoAction, m_menuRedoAction}) {
        connect(action, &QAction::triggered, this, [this] {
            if (m_v2Mode) redoV2();
            else m_scene->undoStack()->redo();
        });
        action->setEnabled(m_scene->undoStack()->canRedo());
    }
    connect(m_scene->undoStack(), &QUndoStack::canUndoChanged, this, [this](bool enabled) {
        if (!m_v2Mode) {
            m_toolbarUndoAction->setEnabled(enabled);
            m_menuUndoAction->setEnabled(enabled);
        }
    });
    connect(m_scene->undoStack(), &QUndoStack::canRedoChanged, this, [this](bool enabled) {
        if (!m_v2Mode) {
            m_toolbarRedoAction->setEnabled(enabled);
            m_menuRedoAction->setEnabled(enabled);
        }
    });
    connect(m_scene->undoStack(), &QUndoStack::indexChanged, this, [this] {
        if (!m_replacingProject) updateProjectTitle();
    });
    connect(m_scene, &BlueprintScene::layoutChanged, this, [this] {
        if (!m_replacingProject) updateProjectTitle();
    });
    connect(m_englishLanguageAction, &QAction::triggered, this,
            [this] { setLanguage(QStringLiteral("en")); });
    connect(m_chineseLanguageAction, &QAction::triggered, this,
            [this] { setLanguage(QStringLiteral("zh_CN")); });
    connect(m_aiSettingsAction, &QAction::triggered, this, [this] {
        AiSettingsDialog dialog(this);
        dialog.exec();
    });
    connect(m_applyPropertiesButton, &QPushButton::clicked, this, [this] { applyProperties(); });
    connect(m_buildProjectButton, &QPushButton::clicked, this, [this] { startBuild(); });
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
        updateModePermissions();
        appendBuildLog(result.success ? tr("Build finished successfully.\n")
                                      : tr("Build failed: %1\n").arg(result.error));
    });
    connect(m_scene, &BlueprintScene::nodeEditRequested, this,
            [this](const QString &nodeId) { editNodeFromCanvas(nodeId); });
    connect(m_scene, &BlueprintScene::contextMenuRequested, this,
            [this](QGraphicsItem *target, const QPoint &screenPosition, const QPointF &scenePosition) {
                showCanvasContextMenu(target, screenPosition, scenePosition);
            });
    connect(m_scene, &QGraphicsScene::selectionChanged, this, [this] {
        invalidateExternalCodeContext();
        updatePropertyEditor();
        updateGenerationUi();
    });
    m_scene->setSemanticChangeHandler([this] {
        if (m_replacingProject) return;
        invalidateExternalCodeContext();
        updatePropertyEditor();
        updateProjectTitle();
        invalidateGenerationContext();
    });
    updatePropertyEditor();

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
    markProjectSaved();
}

MainWindow::~MainWindow()
{
    clearV2BlueprintWatcher();
    cancelV2Catalog();
    cancelV2Compile();
    cancelV2Load();
    if (m_externalCodeDialog)
        QObject::disconnect(m_externalCodeDialog, nullptr, this, nullptr);
    if (m_reviewDialog)
        QObject::disconnect(m_reviewDialog, nullptr, this, nullptr);
    QObject::disconnect(m_generationController, nullptr, this, nullptr);
    qApp->removeTranslator(&m_translator);
    if (m_scene) {
        QObject::disconnect(m_scene->undoStack(), nullptr, this, nullptr);
        QObject::disconnect(m_scene, nullptr, this, nullptr);
        m_scene->setSemanticChangeHandler({});
    }
}

namespace {
QString v2FailureDetail(const QJsonObject &reply,const QString &error) {
    QString text=error;const auto result=reply["result"].toObject();
    if(result.contains("code"))text+="\n"+result["code"].toString()+": "+result["message"].toString();
    for(auto value:result["diagnostics"].toArray()){auto d=value.toObject();text+="\n"+d["path"].toString()+" "+d["code"].toString()+": "+d["message"].toString();}
    if(result["cleanupFailed"].toBool())text+="\n"+MainWindow::tr("Cleanup failed; inspect retained staging file: %1").arg(result["retainedTempPath"].toString());
    return text.trimmed();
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
    m_pendingV2Directory.clear();
    m_pendingV2SaveSourceText.clear();
    m_pendingV2SaveExpectedSha256.clear();
    m_pendingV2SaveAsDirectory.clear();
    m_pendingV2SaveAsSourceText.clear();
    m_pendingV2SaveAsExpectedSha256.clear();
    m_v2PendingPreview = {};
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
            if (m_v2View) m_v2View->setEditorCatalog(m_v2CatalogNodes, currentUnit.unitId);
            emit v2CatalogFinished(true);
            return;
        }
    }
    m_v2CatalogNodes = {};
    if (m_v2View) m_v2View->setEditorCatalog({}, currentUnit.unitId);
    emit v2CatalogFinished(false);
}
bool MainWindow::canUndoV2() const {
    return m_v2Mode
        && m_v2Baseline.value(QStringLiteral("writable")).toBool()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty()
        && !m_v2Dialog
        && m_v2History.canUndo();
}
bool MainWindow::canRedoV2() const {
    return m_v2Mode
        && m_v2Baseline.value(QStringLiteral("writable")).toBool()
        && !m_v2Uncertain
        && m_v2Operation.isEmpty()
        && !m_v2Dialog
        && m_v2History.canRedo();
}
QString MainWindow::v2AcceptedSourceText() const {
    if (!m_v2Mode)
        return {};
    return m_v2Accepted.value(QStringLiteral("readResult")).toObject()
        .value(QStringLiteral("sourceText")).toString();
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
            m_v2View->setOperationStatus({});
        }
    }
    updateModePermissions();
    updateProjectTitle();
    if (m_v2Mode && !isV2SemanticModified() && !m_v2Uncertain
        && m_v2Operation.isEmpty() && !m_v2Dialog && m_v2CompileState == V2CompileState::None) {
        startV2Compile();
    }
}
void MainWindow::undoV2() {
    if (!canUndoV2())
        return;
    ++m_v2InteractionEpoch;
    const auto snapshot = m_v2History.undo();
    applyV2HistoryState(snapshot.acceptedReply, snapshot.editsFromBaseline);
}
void MainWindow::redoV2() {
    if (!canRedoV2())
        return;
    ++m_v2InteractionEpoch;
    const auto snapshot = m_v2History.redo();
    applyV2HistoryState(snapshot.acceptedReply, snapshot.editsFromBaseline);
}
void MainWindow::requestV2TopologyEdits(const QJsonArray &edits) {
    if (!m_v2Mode || !m_v2Operation.isEmpty() || m_v2Dialog || m_v2Uncertain
        || !m_v2Baseline.value(QStringLiteral("writable")).toBool() || edits.isEmpty()) {
        return;
    }
    if (singleV2UnitId(m_v2Accepted.value(QStringLiteral("readResult")).toObject()).isEmpty()) {
        m_v2EditorError = tr("Topology editing is only supported for single-unit Blueprint v2 projects.");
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
bool MainWindow::isV2GenerationAvailable() const {
    return canUseV2BuildExport();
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
void MainWindow::startV2Compile() {
    if (!m_v2Mode || isV2SemanticModified() || m_v2Uncertain || !m_v2Operation.isEmpty() || m_v2Dialog) {
        return;
    }
    cancelV2Compile();
    m_v2CompileContext.reset();
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();

    QString diskError;
    if (!verifyV2DiskBlueprintUnchanged(m_v2Directory, m_v2BaselineSourceText, m_v2BaselineSha256, &diskError)) {
        m_v2CompileState = V2CompileState::Failed;
        m_v2CompileErrorCode = QStringLiteral("SOURCE_CHANGED");
        m_v2CompileError = diskError;
        updateModePermissions();
        const quint64 serial = m_v2CompileSerial;
        const quint64 epoch = m_projectEpoch;
        QTimer::singleShot(0, this, [this, serial, epoch] {
            if (m_v2Mode && m_projectEpoch == epoch && m_v2CompileSerial == serial)
                emit v2CompileFinished(false);
        });
        return;
    }

    PendingV2Compile pending;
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

    const auto failCompile = [this](const QString &code, const QString &detail) {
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
        updateModePermissions();
        emit v2CompileFinished(false);
    };

    if (!error.isEmpty() || outcome != BlueprintV2TransportOutcome::Reply) {
        failCompile(QStringLiteral("COMPILE_TRANSPORT_FAILED"), error);
        return;
    }
    const auto result = reply.value(QStringLiteral("result")).toObject();
    if (reply.value(QStringLiteral("canGenerate")) != true
        || result.value(QStringLiteral("status")).toString() != QLatin1String("compiled")) {
        failCompile(result.value(QStringLiteral("code")).toString(), v2FailureDetail(reply, error));
        return;
    }

    QString parseError;
    auto plan = BlueprintV2Runtime::parseCompileReply(reply, pending->expectedSha256, &parseError);
    if (!plan || plan->documentSha256 != pending->expectedSha256) {
        failCompile(QStringLiteral("COMPILE_BRIDGE_REJECTED"),
                    parseError.isEmpty()
                        ? tr("Compile response did not match the expected Blueprint v2 snapshot.")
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
    m_v2CompileState = V2CompileState::Compiled;
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    m_buildDock->show();
    updateModePermissions();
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
    // Verify before any transition prompt can discard the current draft.
    if ((operation == "load" || operation == "create") && error.isEmpty()
        && reply["result"].toObject()["status"] == "loaded"
        && reply["result"].toObject()["sha256"].toString()
            != WorkspaceIo::sha256(reply["readResult"].toObject()["sourceText"].toString().toUtf8())) {
        m_pendingV2Directory.clear();
        m_createOriginUnchanged = {};
        statusBar()->showMessage(tr("Loaded Blueprint v2 hash does not match source text."));
        updateModePermissions();
        if (operation == "create") emit v2CreateFinished(false);
        else emit v2LoadFinished(false);
        return;
    }
    if (operation == QLatin1String("load")) {
        if (m_pendingV2Directory.isEmpty()) return;
        const auto directory = m_pendingV2Directory;
        const auto registry = m_pendingV2Registry;
        m_pendingV2Directory.clear();
        if (!error.isEmpty() || reply["readResult"].toObject()["status"] != "read") {
            statusBar()->showMessage(tr("Cannot open Blueprint v2: %1").arg(v2FailureDetail(reply,error)));
            emit v2LoadFinished(false);
            return;
        }
        if (m_buildService->isRunning()) { emit v2LoadFinished(false); return; }
        const auto reloadTarget = [this,directory,registry] {
            m_pendingV2Directory = directory;
            m_pendingV2Registry = registry;
            m_v2Operation = QStringLiteral("load");
            m_v2Reader->load(directory,registry);
        };
        if (m_v2Mode && !confirmV2Transition(reloadTarget)) { emit v2LoadFinished(false); return; }
        acceptV2Load(reply,directory,registry);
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
        const auto unchanged = std::move(m_createOriginUnchanged);
        if (success && (!unchanged || !unchanged() || m_workspaceBrowser->hasUnsavedChanges())) {
            statusBar()->showMessage(tr("Project created, but the current draft changed. Open the new project separately."));
            updateModePermissions();
            emit v2CreateFinished(false);
            return;
        }
        if (!success) {
            const QString msg = tr("Cannot create Blueprint v2: %1").arg(v2FailureDetail(reply, error));
            statusBar()->showMessage(msg);
            if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(msg);
            updateModePermissions();
            emit v2CreateFinished(false);
            return;
        }
        const QPointer<MainWindow> guard(this);
        acceptV2Load(reply, directory, registry, /*alreadyConfirmed=*/true);
        if (guard) emit v2CreateFinished(true);
        return;
    }
    if (operation == QLatin1String("preview")) {
        const PendingV2Preview pending = std::move(m_v2PendingPreview);
        m_v2PendingPreview = {};
        const bool success = error.isEmpty() && reply["result"].toObject()["status"] == "prepared";
        if (success) {
            m_v2History.push(reply, pending.candidateEdits);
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
            const QString detail = v2FailureDetail(reply, error);
            if (pending.source == V2PreviewSource::EditDialog && m_v2Dialog) {
                m_v2Dialog->showError(tr("Preview rejected. Check the field and location below.\n%1").arg(detail));
            } else {
                m_v2EditorError = tr("Topology edit rejected.\n%1").arg(detail);
                statusBar()->showMessage(m_v2EditorError);
                if (m_v2View) m_v2View->setOperationStatus(m_v2EditorError);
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
        // Busy-state UI changes can resize the viewport without a user edit.
        // Use the original view for a clean layout, but keep in-flight moves.
        const BlueprintV2Layout capturedLayout = m_v2LayoutDirty
            ? m_v2View->exportLayout() : m_pendingV2SaveAsLayout;
        m_pendingV2SaveAsLayout = {};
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
            m_v2CompileContext.reset();
            m_v2CompileError.clear();
            m_v2CompileErrorCode.clear();
            m_v2LastGenerationError.clear();
            m_v2CompileState = V2CompileState::None;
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
                if (m_v2View) m_v2View->setReply(reply["readResult"].toObject());
            }
            statusBar()->showMessage(copied ? tr("Blueprint v2 saved to new directory.")
                : tr("Blueprint saved, but its layout was not copied. %1").arg(layoutError));
            if (m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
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
            ? tr("Blueprint v2 Save As verification failed: saved bytes or SHA-256 did not match accepted draft; original project retained.")
            : outcome == BlueprintV2TransportOutcome::Unknown
                ? tr("Blueprint v2 Save As outcome unknown for the target directory; original project retained.")
                : tr("Blueprint v2 Save As failed; original project retained.");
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
        auto resume = std::move(m_v2Resume);
        clearV2Resume();
        if (success) {
            m_v2Baseline = reply;
            m_v2Baseline["writable"] = true;
            m_v2Accepted = m_v2Baseline;
            m_v2Edits = {};
            m_v2Uncertain = false;
            m_v2EditorError.clear();
            m_v2BaselineSourceText = returnedSource;
            m_v2BaselineSha256 = returnedSourceSha;
            m_v2History.reset(m_v2Baseline);
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
            {
                const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
                m_v2View->setReply(reply["readResult"].toObject());
            }
            statusBar()->showMessage(tr("Blueprint v2 saved and verified."));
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
                        ? tr("Blueprint v2 was not written; draft retained and saving can be retried.")
                        : tr("Blueprint v2 save failed; draft retained.");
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
        } else if (success && m_v2Mode && savedEpoch == m_projectEpoch && savedDocumentEpoch == m_v2DocumentEpoch &&
                   savedSemanticEpoch == m_v2SemanticEpoch && savedDirectory == m_v2Directory &&
                   m_v2Operation.isEmpty() && !m_v2Dialog && !isV2SemanticModified() && !m_v2Uncertain &&
                   m_v2CompileState == V2CompileState::None) {
            startV2Compile();
        }
    }
}
void MainWindow::acceptV2Load(const QJsonObject &reply,const QString &directory,const QJsonObject &registry,bool alreadyConfirmed) {
    const auto serial=m_v2LoadSerial;
    if(!alreadyConfirmed){
        if(!confirmProjectTransition()||serial!=m_v2LoadSerial||!m_workspaceBrowser->requestCanDiscardChanges()||serial!=m_v2LoadSerial){emit v2LoadFinished(false);return;}
    }
    if(!m_v2Mode&&isModified()){const QScopedValueRollback<bool> replacing(m_replacingProject,true);QString error;if(!m_scene->resetDocument(m_savedDocument,m_savedLayout,&error)){emit v2LoadFinished(false);return;}}
    resetProjectGenerationContext();m_scene->cancelConnection();
    cancelV2Catalog();
    ++m_v2InteractionEpoch;
    ++m_v2DocumentEpoch;
    ++m_v2SemanticEpoch;
    clearV2Resume();
    if(!m_v2Mode){m_legacyPropertiesVisible=!m_propertiesDock->isHidden();m_legacyBuildVisible=!m_buildDock->isHidden();}
    m_propertiesDock->hide();m_buildDock->hide();m_v2Mode=true;m_v2Directory=directory;m_v2CanonicalDirectory=resolveCanonicalPath(directory);m_v2Registry=registry;m_v2Baseline=reply;m_v2Accepted=reply;m_v2Edits={};m_v2Uncertain=false;
    m_v2EditorError.clear();
    m_v2CatalogNodes = {};
    m_v2History.reset(reply);
    m_v2BaselineSourceText = reply["readResult"].toObject()["sourceText"].toString();
    m_v2BaselineSha256 = WorkspaceIo::sha256(m_v2BaselineSourceText.toUtf8());
    m_v2CompileContext.reset();
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    m_v2CompileState = V2CompileState::None;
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
        m_canvasStack->setCurrentWidget(m_v2View);
        m_view->setEnabled(false);
        updateModePermissions();
        if (m_canvasStack->layout()) {
            m_canvasStack->layout()->activate();
        }
        if (m_v2View->isVisible() && m_v2View->layout()) {
            m_v2View->layout()->activate();
        }
        m_v2View->openDocument(reply["readResult"].toObject(),
                               (layoutOpened && layoutFound) ? &loadedLayout : nullptr);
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
        if (m_v2CompileState == V2CompileState::None) {
            startV2Compile();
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
    if (!m_v2LayoutStore->save(layout, error)) {
        m_v2LayoutWritable = false;
        m_v2LayoutDirty = true;
        m_v2LayoutNotice = V2LayoutNotice::SaveFailed;
        m_v2LayoutErrorDetail = error;
        updateV2LayoutUi();
        updateProjectTitle();
        statusBar()->showMessage(tr("Blueprint v2 layout save failed: %1").arg(error));
        emit v2LayoutSaveFinished(false);
        return false;
    }
    m_v2LayoutDirty = false;
    m_v2LayoutNotice = V2LayoutNotice::Saved;
    m_v2LayoutErrorDetail.clear();
    updateV2LayoutUi();
    updateProjectTitle();
    statusBar()->showMessage(tr("Blueprint v2 layout saved."));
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
        case V2LayoutNotice::Saved:
            notice = tr("Blueprint v2 layout saved.");
            break;
        case V2LayoutNotice::SaveFailed:
            notice = tr("Blueprint v2 layout save failed: %1").arg(m_v2LayoutErrorDetail);
            break;
        }
    }
    m_v2View->setLayoutSaveState(canSaveLayout, m_v2Mode && m_v2LayoutDirty, notice);
}
void MainWindow::editV2Values() {
    if(!m_v2Mode||!m_v2Operation.isEmpty()||m_v2Dialog||m_v2Uncertain||!m_v2Baseline["writable"].toBool())return;
    ++m_v2InteractionEpoch;
    BlueprintV2EditDialog dialog(m_v2Accepted["editTargets"].toObject(),m_v2View->selectedSourceIndex(),m_v2Baseline["editTargets"].toObject(),m_v2Edits,this);m_v2Dialog=&dialog;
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
            m_v2History.push(m_v2Baseline, {});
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
        statusBar()->showMessage(tr("Cannot create Blueprint v2: %1").arg(error));
        if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
        emit v2CreateFinished(false);
    };
    if (m_buildService->isRunning()) { failed(tr("Finish the active build before creating Blueprint v2.")); return; }
    if (directory.trimmed().isEmpty() || projectId.trimmed().isEmpty()
        || projectName.trimmed().isEmpty() || targetId.trimmed().isEmpty()
        || !registry.contains(QStringLiteral("descriptors"))
        || !registry.contains(QStringLiteral("trustedLocks"))) {
        failed(tr("Directory, project ID, project name, target ID, and trusted registry are required."));
        return;
    }
    if (m_v2Mode) {
        if (!confirmV2Transition([this, directory, projectId, projectName, targetId, registry] {
                createV2Project(directory, projectId, projectName, targetId, registry);
            })) {
            if (m_v2Operation != QLatin1String("save"))
                emit v2CreateFinished(false);
            return;
        }
    } else {
        const quint64 epoch = m_projectEpoch;
        if (!confirmProjectTransition() || m_v2Mode || m_projectEpoch != epoch
            || !m_workspaceBrowser->requestCanDiscardChanges() || m_v2Mode || m_projectEpoch != epoch) {
            emit v2CreateFinished(false);
            return;
        }
    }
    cancelV2Load();
    m_pendingV2Directory = normalizedProjectDirectory(directory);
    m_pendingV2Registry = registry;
    // A confirmed discard only covers the state visible when Create was dispatched.
    m_createOriginUnchanged = [this, epoch = m_projectEpoch, interaction = m_v2InteractionEpoch,
                               document = m_document, layout = m_scene->layoutSnapshot()] {
        return epoch == m_projectEpoch && interaction == m_v2InteractionEpoch
            && document == m_document && layout == m_scene->layoutSnapshot();
    };
    m_v2Operation = QStringLiteral("create");
    updateModePermissions();
    statusBar()->showMessage(tr("Creating Blueprint v2 project…"));
    if (m_v2Mode && m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
    m_v2Reader->createProject(m_pendingV2Directory, projectId, projectName, targetId, registry);
}
void MainWindow::chooseNewV2Project() {
    if (isV2WriteInFlight() || m_v2Operation == QLatin1String("preview") || m_v2Dialog) return;
    if (m_v2Mode) ++m_v2InteractionEpoch;
    BlueprintV2ProjectDialog dialog(this);
    dialog.setConfiguration(m_v2NodeExecutable, m_v2ReaderEntry);
    if (dialog.exec() == QDialog::Accepted) {
        createV2Project(dialog.directory(), dialog.projectId(), dialog.projectName(), dialog.targetId(), dialog.registry());
    }
}
void MainWindow::openV2Project(const QString &directory, const QString &bundlePath) {
    if(isV2WriteInFlight()||m_v2Operation=="preview"||m_v2Dialog)return;
    cancelV2Load();
    const auto failed = [this](const QString &error) { statusBar()->showMessage(tr("Cannot open Blueprint v2: %1").arg(error)); emit v2LoadFinished(false); };
    if (m_buildService->isRunning()) { failed(tr("Finish the active build before opening Blueprint v2.")); return; }
    const auto readUtf8 = [](const QString &path, qsizetype limit, QString &text) {
        QFile file(path); if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return false;
        const auto bytes = file.read(limit + 1); QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
        text = decoder.decode(bytes); return file.error() == QFileDevice::NoError && bytes.size() <= limit && !decoder.hasError();
    };
    QString source;
    if (!readUtf8(QDir(directory).filePath("blueprint.json"), 8 * 1024 * 1024, source)) { failed(tr("Cannot read blueprint.json as UTF-8 (limit: 8 MiB).")); return; }
    QJsonObject registry{{"descriptors", QJsonArray()}, {"trustedLocks", QJsonArray()}};
    if (!bundlePath.isEmpty()) {
        QString text; QJsonParseError error;
        if (!readUtf8(bundlePath, 16 * 1024 * 1024, text)) { failed(tr("Cannot read the trusted declaration bundle.")); return; }
        const auto bundle = QJsonDocument::fromJson(text.toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !bundle.isObject() || !bundle.object().contains("descriptors") || !bundle.object().contains("trustedLocks")) { failed(tr("Invalid trusted declaration bundle: descriptors and trustedLocks are required.")); return; }
        registry = bundle.object();
    }
    m_pendingV2Directory = normalizedProjectDirectory(directory);
    m_pendingV2Registry=registry;m_v2Operation="load";
    m_v2Reader->load(m_pendingV2Directory, registry);
}
void MainWindow::chooseOpenV2Project() {
    if (m_v2Mode) ++m_v2InteractionEpoch;
    QDialog dialog(this); dialog.setObjectName("openV2ProjectDialog"); dialog.setWindowTitle(tr("Open Blueprint v2"));
    auto *layout = new QFormLayout(&dialog);
    auto *directory = new QLineEdit(&dialog); directory->setObjectName("v2ProjectDirectoryEdit");
    auto *bundle = new QLineEdit(&dialog); bundle->setObjectName("v2TrustedBundleEdit");
    auto *browse = new QPushButton(tr("Browse..."), &dialog), *trustBrowse = new QPushButton(tr("Browse..."), &dialog);
    auto *projectRow = new QWidget(&dialog); auto *pr = new QHBoxLayout(projectRow); pr->setContentsMargins(0,0,0,0); pr->addWidget(directory); pr->addWidget(browse);
    auto *bundleRow = new QWidget(&dialog); auto *br = new QHBoxLayout(bundleRow); br->setContentsMargins(0,0,0,0); br->addWidget(bundle); br->addWidget(trustBrowse);
    layout->addRow(tr("Project directory"), projectRow); layout->addRow(tr("Trusted declaration bundle (optional)"), bundleRow);
    auto *note = new QLabel(tr("Default: no plugins. The optional bundle is independent trusted metadata; it does not install or execute plugins."), &dialog); note->setWordWrap(true); layout->addRow(note);
    connect(browse, &QPushButton::clicked, &dialog, [&] { auto path = QFileDialog::getExistingDirectory(&dialog, tr("Project directory")); if (!path.isEmpty()) directory->setText(path); });
    connect(trustBrowse, &QPushButton::clicked, &dialog, [&] { auto path = QFileDialog::getOpenFileName(&dialog, tr("Trusted declaration bundle"), {}, "JSON (*.json)"); if (!path.isEmpty()) bundle->setText(path); });
    auto *buttons = new QDialogButtonBox(&dialog); layout->addRow(buttons);
    buttons->addButton(tr("Open"), QDialogButtonBox::AcceptRole);
    buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(650, 200); if (dialog.exec() == QDialog::Accepted) openV2Project(directory->text(), bundle->text());
}
void MainWindow::exitV2Mode() {
    if(m_v2Mode&&!confirmV2Transition([this]{exitV2Mode();}))return;
    leaveV2Mode();
}
void MainWindow::leaveV2Mode() {
    const bool wasV2 = m_v2Mode;
    if (wasV2) {
        resetProjectGenerationContext();
        ++m_v2InteractionEpoch;
        ++m_v2DocumentEpoch;
        ++m_v2SemanticEpoch;
        clearV2Resume();
    }
    cancelV2Catalog();
    cancelV2Compile();
    cancelV2Load();
    m_v2Mode = false;
    m_v2Directory.clear();
    m_v2CanonicalDirectory.clear();
    m_v2BaselineSourceText.clear();
    m_v2BaselineSha256.clear();
    m_v2Edits = {};
    m_v2CatalogNodes = {};
    m_v2History.clear();
    m_v2PendingPreview = {};
    m_v2EditorError.clear();
    m_v2Uncertain = false;
    m_v2CompileContext.reset();
    m_v2CompileState = V2CompileState::None;
    m_v2CompileError.clear();
    m_v2CompileErrorCode.clear();
    m_v2LastGenerationError.clear();
    m_v2LayoutStore = std::make_unique<BlueprintV2LayoutStore>();
    m_v2LayoutWritable = false;
    m_v2LayoutDirty = false;
    m_v2LayoutNotice = V2LayoutNotice::None;
    m_v2LayoutErrorDetail.clear();
    {
        const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
        if (m_v2View) {
            m_v2View->setEditorCatalog({}, {});
            m_v2View->setEditorState(false, false, false, {});
            m_v2View->clearDocument();
        }
    }
    m_canvasStack->setCurrentWidget(m_view); m_view->setEnabled(true);
    if (wasV2) { m_propertiesDock->setVisible(m_legacyPropertiesVisible); m_buildDock->setVisible(m_legacyBuildVisible); }
    updateModePermissions(); updateProjectTitle(); updatePropertyEditor();
}
void MainWindow::updateModePermissions() {
    const bool writable = !m_v2Mode;
    const bool buildExportAvailable = !m_v2Mode || canUseV2BuildExport();
    for (auto *action : {m_saveProjectAction, m_saveProjectAsAction, m_deleteAction, m_connectAction, m_cancelConnectionAction}) action->setEnabled(writable);
    for (const auto &entry : m_addNodeActions) entry.second->setEnabled(writable);
    m_addNodeButton->setEnabled(writable); m_connectionLabelEdit->setEnabled(writable);
    m_exitV2Action->setEnabled(m_v2Mode);
    m_propertiesDockAction->setEnabled(writable); m_buildDockAction->setEnabled(buildExportAvailable);
    m_toolbarUndoAction->setEnabled(writable ? m_scene->undoStack()->canUndo() : canUndoV2());
    m_menuUndoAction->setEnabled(m_toolbarUndoAction->isEnabled());
    m_toolbarRedoAction->setEnabled(writable ? m_scene->undoStack()->canRedo() : canRedoV2());
    m_menuRedoAction->setEnabled(m_toolbarRedoAction->isEnabled());
    m_toolbarBuildAction->setEnabled(buildExportAvailable && !m_buildService->isRunning());
    m_buildProjectButton->setEnabled(buildExportAvailable && !m_buildService->isRunning());
    m_toolbarExportAction->setEnabled(buildExportAvailable);
    m_exportProjectButton->setEnabled(buildExportAvailable);
    m_buildDock->widget()->setEnabled(buildExportAvailable); m_propertiesDock->widget()->setEnabled(writable);
    m_workspaceBrowser->setReadOnly(m_v2Mode); updateGenerationUi();
    if(m_v2Mode){const bool busy=!m_v2Operation.isEmpty();const bool editable=m_v2Baseline["writable"].toBool()&&!m_v2Uncertain;
        const QString policy=m_v2Baseline["readOnlyReason"].toString();
        m_saveProjectAction->setEnabled(editable&&!busy&&isV2SemanticModified());
        m_saveProjectAsAction->setEnabled(editable&&!busy&&!m_v2Dialog&&!m_buildService->isRunning());
        m_v2View->setEditState(editable,busy,m_v2Uncertain?tr("Save outcome unknown; explicit reload required"):policy.isEmpty()?QString():tr("Directory protection prevents editing (%1)").arg(policy));
        m_v2View->setEditorState(editable&&!busy&&!m_v2Dialog, canUndoV2(), canRedoV2(), m_v2EditorError);
        m_v2View->setGenerationCapability(canUseV2BuildExport(), m_v2CompileError);
        for(auto *action:{m_newProjectAction,m_newV2Action,m_openProjectAction,m_openV2Action,m_exitV2Action})action->setEnabled(!busy);
    }else{
        const bool v2WriteBusy = isV2WriteInFlight();
        for(auto *action:{m_newProjectAction,m_newV2Action,m_openProjectAction,m_openV2Action})action->setEnabled(!v2WriteBusy);
    }
    updateV2LayoutUi();
}

bool MainWindow::newProject()
{
    if(isV2WriteInFlight()||m_v2Operation=="preview"||m_v2Dialog)return false;
    if(m_v2Mode&&!confirmV2Transition([this]{newProject();}))return false;
    if (!confirmProjectTransition()) return false;
    const QScopedValueRollback<bool> replacing(m_replacingProject, true);
    QString error;
    if (!m_scene->resetDocument(blankBlueprint(), {}, &error)) return false;
    leaveV2Mode();
    resetProjectGenerationContext();
    m_projectDirectory.clear();
    m_scene->setDragConnectionLabel(m_connectionLabelEdit->text());
    markProjectSaved();
    updatePropertyEditor();
    resetCanvasView(m_view);
    return true;
}

bool MainWindow::openProject(const QString &directory)
{
    if(isV2WriteInFlight()||m_v2Operation=="preview"||m_v2Dialog)return false;
    QString error;
    auto project = BlueprintProjectStore::load(directory, &error);
    if (!project) {
        QMessageBox::critical(this, tr("Cannot open blueprint project"), error);
        return false;
    }
    if(m_v2Mode&&!confirmV2Transition([this,directory]{openProject(directory);}))return false;
    if (!confirmProjectTransition()) return false;
    // Saving in the prompt may have replaced the very project being opened.
    if (sameProjectDirectory(normalizedProjectDirectory(directory), m_projectDirectory)) {
        project = BlueprintProjectStore::load(directory, &error);
        if (!project) {
            QMessageBox::critical(this, tr("Cannot open blueprint project"), error);
            return false;
        }
    }
    const QScopedValueRollback<bool> replacing(m_replacingProject, true);
    if (!m_scene->resetDocument(project->document, project->layout, &error)) {
        QMessageBox::critical(this, tr("Cannot open blueprint project"), error);
        return false;
    }
    leaveV2Mode();
    resetProjectGenerationContext();
    m_projectDirectory = normalizedProjectDirectory(directory);
    m_scene->setDragConnectionLabel(m_connectionLabelEdit->text());
    markProjectSaved();
    updatePropertyEditor();
    resetCanvasView(m_view);
    fitViewToNodeItems(m_view);
    return true;
}

bool MainWindow::saveProject()
{
    if (m_v2Mode) {
        if(!m_v2Operation.isEmpty()||m_v2Dialog||m_v2Uncertain||!m_v2Baseline["writable"].toBool()||m_v2Edits.isEmpty())return false;
        const QString acceptedSource = v2AcceptedSourceText();
        if (acceptedSource.isEmpty()) return false;
        m_pendingV2SaveSourceText = acceptedSource;
        m_pendingV2SaveExpectedSha256 = WorkspaceIo::sha256(acceptedSource.toUtf8());
        invalidateV2GenerationContext({}, /*clearCompiledPlan=*/true, /*showFeedback=*/false);
        m_v2Operation="save";updateModePermissions();statusBar()->showMessage(tr("Saving Blueprint v2…"));m_v2View->setOperationStatus(statusBar()->currentMessage());
        m_v2Reader->save(m_v2Directory,m_v2Baseline["readResult"].toObject()["sourceText"].toString(),m_v2Baseline["result"].toObject()["sha256"].toString(),m_v2Edits,m_v2Registry);return true;
    }
    if (isV2WriteInFlight()) return false;
    return m_projectDirectory.isEmpty() ? chooseSaveProjectDirectory()
                                       : saveProjectAs(m_projectDirectory);
}

bool MainWindow::saveProjectAs(const QString &directory)
{
    if (m_v2Mode) {
        if (!m_v2Operation.isEmpty() || m_v2Dialog || m_v2Uncertain
            || !m_v2Baseline.value(QStringLiteral("writable")).toBool()
            || m_buildService->isRunning()) {
            return false;
        }
        const QString trimmed = directory.trimmed();
        const QString acceptedSource = v2AcceptedSourceText();
        if (trimmed.isEmpty() || acceptedSource.isEmpty())
            return false;
        ++m_v2InteractionEpoch;
        m_pendingV2SaveAsDirectory = normalizedProjectDirectory(trimmed);
        m_pendingV2SaveAsSourceText = acceptedSource;
        m_pendingV2SaveAsExpectedSha256 = WorkspaceIo::sha256(acceptedSource.toUtf8());
        m_pendingV2SaveAsLayout = m_v2View->exportLayout();
        m_v2Operation = QStringLiteral("save-as");
        updateModePermissions();
        statusBar()->showMessage(tr("Saving Blueprint v2 as…"));
        if (m_v2View) m_v2View->setOperationStatus(statusBar()->currentMessage());
        m_v2Reader->saveAs(m_pendingV2SaveAsDirectory, acceptedSource, m_v2Registry);
        return true;
    }
    if (isV2WriteInFlight()) return false;
    if (directory.isEmpty()) return false;
    const quint64 epoch = m_projectEpoch;
    const QString normalized = normalizedProjectDirectory(directory);
    if (!sameProjectDirectory(normalized, m_projectDirectory)
        && (QFileInfo::exists(QDir(directory).filePath(QStringLiteral("blueprint.json")))
            || QFileInfo::exists(QDir(directory).filePath(QStringLiteral("layout.json"))))) {
        QMessageBox prompt(QMessageBox::Warning, tr("Replace blueprint project"),
                           tr("This directory already contains blueprint project files. Replace them with the current project?"),
                           QMessageBox::NoButton, this);
        prompt.setObjectName(QStringLiteral("replaceBlueprintProjectDialog"));
        auto *replace = prompt.addButton(tr("Replace"), QMessageBox::AcceptRole);
        replace->setObjectName(QStringLiteral("replaceBlueprintProjectButton"));
        auto *cancel = prompt.addButton(tr("Cancel"), QMessageBox::RejectRole);
        cancel->setObjectName(QStringLiteral("cancelBlueprintChangesButton"));
        prompt.setDefaultButton(cancel);
        prompt.setEscapeButton(cancel);
        prompt.exec();
        if (prompt.clickedButton() != replace) return false;
    }
    // A reader completion can switch projects while the confirmation runs its event loop.
    if (m_v2Mode || m_projectEpoch != epoch) return false;
    QString error;
    if (!BlueprintProjectStore::save(directory, m_document, m_scene->layoutSnapshot(), &error)) {
        QMessageBox::critical(this, tr("Cannot save blueprint project"), error);
        return false;
    }
    if (!sameProjectDirectory(normalized, m_projectDirectory)) resetProjectGenerationContext();
    m_projectDirectory = normalized;
    markProjectSaved();
    return true;
}

QString MainWindow::projectDirectory() const { return m_v2Mode ? m_v2Directory : m_projectDirectory; }

bool MainWindow::isModified() const
{
    if (m_v2Mode) {
        return isV2SemanticModified() || isV2LayoutModified();
    }
    return m_document != m_savedDocument || m_scene->layoutSnapshot() != m_savedLayout;
}

void MainWindow::markProjectSaved()
{
    m_savedDocument = m_document;
    m_savedLayout = m_scene->layoutSnapshot();
    m_scene->undoStack()->setClean();
    updateProjectTitle();
}

void MainWindow::updateProjectTitle()
{
    QString title = tr("Blueprint Editor");
    if (m_v2Mode) { setWindowTitle(title + " — " + m_v2Accepted["readResult"].toObject()["document"].toObject()["projectName"].toString() + " — " + (m_v2Baseline["writable"].toBool()?tr("Blueprint v2"):tr("Blueprint v2 (read-only)"))+(isModified()?" *":"")); return; }
    if (!m_projectDirectory.isEmpty())
        title += QStringLiteral(" — ") + QFileInfo(m_projectDirectory).fileName();
    if (isModified()) title += QStringLiteral(" *");
    setWindowTitle(title);
}

bool MainWindow::confirmProjectTransition()
{
    if (m_v2Mode) return true;
    if (!isModified()) return true;
    QMessageBox prompt(QMessageBox::Warning, tr("Unsaved blueprint changes"),
                       tr("Save changes to the current blueprint project?"),
                       QMessageBox::NoButton, this);
    prompt.setObjectName(QStringLiteral("unsavedBlueprintChangesDialog"));
    // Custom button texts keep the editor language even when qtbase translations are absent.
    auto *save = prompt.addButton(tr("Save"), QMessageBox::AcceptRole);
    save->setObjectName(QStringLiteral("saveBlueprintChangesButton"));
    auto *discard = prompt.addButton(tr("Discard"), QMessageBox::DestructiveRole);
    discard->setObjectName(QStringLiteral("discardBlueprintChangesButton"));
    auto *cancel = prompt.addButton(tr("Cancel"), QMessageBox::RejectRole);
    cancel->setObjectName(QStringLiteral("cancelBlueprintChangesButton"));
    prompt.setDefaultButton(save);
    prompt.setEscapeButton(cancel);
    prompt.exec();
    if (prompt.clickedButton() == save) return saveProject();
    return prompt.clickedButton() == discard;
}

bool MainWindow::chooseSaveProjectDirectory()
{
    const QString initial = m_v2Mode ? m_v2Directory : m_projectDirectory;
    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Save blueprint project as"),
        initial.isEmpty() ? QDir::currentPath() : initial);
    return !directory.isEmpty() && saveProjectAs(directory);
}

void MainWindow::chooseOpenProjectDirectory()
{
    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Open blueprint project"),
        m_projectDirectory.isEmpty() ? QDir::currentPath() : m_projectDirectory);
    if (!directory.isEmpty()) openProject(directory);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (isV2WriteInFlight()) { event->ignore(); return; }
    if(m_v2Mode&&!confirmV2Transition([this]{close();})){event->ignore();return;}
    if (!confirmProjectTransition()) {
        event->ignore();
        return;
    }
    // Blueprint Discard only approves closing; source Discard changes the buffer.
    // Ask the blueprint owner first so cancelling it cannot discard source edits.
    if (!m_workspaceBrowser->requestCanDiscardChanges()) {
        event->ignore();
        return;
    }
    resetProjectGenerationContext();
    cancelV2Catalog();
    cancelV2Compile();
    cancelV2Load();
    event->accept();
}

void MainWindow::resetProjectGenerationContext()
{
    ++m_projectEpoch;
    invalidateExternalCodeContext();
    cancelV2Compile();
    m_reviewRegenerating = false;
    m_v2ActiveGeneration.reset();
    m_v2ReviewContext.reset();
    m_v2LastGenerationError.clear();
    clearV2BlueprintWatcher();
    m_generationSnapshot = {};
    m_generationNodeId.clear();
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

bool MainWindow::addNodeOfType(NodeType type)
{
    const QPointF center = m_view->mapToScene(m_view->viewport()->rect().center());
    const qsizetype ordinal = m_document.nodes.size();
    return addNodeOfTypeAt(type, center + QPointF((ordinal % 3) * 220.0, (ordinal / 3) * 140.0));
}

bool MainWindow::addNodeOfTypeAt(NodeType type, const QPointF &scenePosition)
{
    if (m_v2Mode) return false;
    int number = 1;
    QString id;
    do {
        id = QStringLiteral("node-%1").arg(number++);
    } while (m_scene->nodeItem(id));

    BlueprintNode node;
    node.id = id;
    node.type = type;
    node.name = nodeTypeDisplayName(type);
    const bool added = m_scene->addNode(node, scenePosition);
    if (added) {
        m_scene->clearSelection();
        m_scene->nodeItem(id)->setSelected(true);
    }
    return added;
}

const BlueprintDocument &MainWindow::document() const
{
    return m_document;
}

BlueprintScene *MainWindow::scene() const
{
    return m_scene;
}

QGraphicsView *MainWindow::graphicsView() const
{
    return m_v2Mode ? m_v2View->graphicsView() : m_view;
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

    // Custom drawn items read the active colours while painting, so the scene has to be
    // invalidated to repaint them with the new theme.
    m_scene->update();

    if (m_v2View) m_v2View->refreshPresentation();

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
    m_newV2Action->setText(tr("New Blueprint v2...")); m_openV2Action->setText(tr("Open Blueprint v2...")); m_saveV2LayoutAction->setText(tr("Save Blueprint v2 layout")); m_exitV2Action->setText(tr("Return to Schema 1 project"));
    updateV2LayoutUi();
    updateProjectTitle();
    m_fileMenu->setTitle(tr("File"));
    m_newProjectAction->setText(tr("New"));
    m_openProjectAction->setText(tr("Open..."));
    m_saveProjectAction->setText(tr("Save"));
    m_saveProjectAsAction->setText(tr("Save As..."));
    m_blueprintToolbar->setWindowTitle(tr("Blueprint"));
    m_addNodeButton->setText(tr("Add node"));
    for (const auto &[type, action] : m_addNodeActions) {
        action->setText(nodeTypeDisplayName(type));
    }
    m_connectionLabelEdit->setPlaceholderText(tr("Edge label (optional)"));
    m_connectionLabelEdit->setToolTip(tr("Label for the next source-to-target connection"));
    m_deleteAction->setText(tr("Delete"));
    m_connectAction->setText(tr("Connect: choose source then target"));
    m_cancelConnectionAction->setText(tr("Cancel connection"));
    m_toolbarUndoAction->setText(tr("Undo"));
    m_toolbarRedoAction->setText(tr("Redo"));
    m_editMenu->setTitle(tr("Edit"));
    m_menuUndoAction->setText(tr("Undo"));
    m_menuRedoAction->setText(tr("Redo"));
    m_viewMenu->setTitle(tr("View"));
    m_selectAllAction->setText(tr("Select All"));
    m_fitViewAction->setText(tr("Fit View"));
    m_resetViewAction->setText(tr("Reset View"));
    m_aiMenu->setTitle(tr("AI"));
    m_aiSettingsAction->setText(tr("AI Settings..."));
    m_generateAction->setText(tr("Generate runtime module"));
    m_generateLegacyAction->setText(tr("Generate module only (legacy v1)"));
    m_cancelGenerationAction->setText(tr("Cancel generation"));
    m_resumeReviewAction->setText(tr("Resume review"));
    if (m_v2Mode) {
        updateModePermissions();
    } else {
        updateGenerationUi();
    }
    m_languageMenu->setTitle(tr("Language"));
    m_englishLanguageAction->setText(tr("English"));
    m_chineseLanguageAction->setText(tr("Chinese"));
    m_themeMenu->setTitle(tr("Theme"));
    m_lightThemeAction->setText(tr("Light"));
    m_darkThemeAction->setText(tr("Dark"));

    m_propertiesDock->setWindowTitle(tr("Properties"));
    m_propertiesDockAction->setText(tr("Properties"));
    m_nodePropertiesEditor->retranslateUi();
    m_applyPropertiesButton->setText(tr("Apply"));
    m_manageExternalCodeButton->setText(tr("Manage external code..."));

    m_buildDock->setWindowTitle(tr("Build and export"));
    m_workspaceDock->setWindowTitle(tr("Workspace Editor"));
    m_workspaceDockAction->setText(tr("Workspace Editor"));
    m_buildDockAction->setText(tr("Build and export"));
    m_resetLayoutAction->setText(tr("Reset Layout"));
    m_workspacePathEdit->setToolTip(tr("Workspace root containing generated-project"));
    m_browseWorkspaceButton->setText(tr("Browse..."));
    m_browseWorkspaceButton->setToolTip(tr("Choose an existing workspace directory"));
    m_configureArgumentsEdit->setPlaceholderText(
        tr("For example: -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.x/mingw_64"));
    setFormLabel(m_buildForm, m_workspacePathRow, tr("Workspace root"));
    setFormLabel(m_buildForm, m_buildDirectoryEdit, tr("Build directory"));
    setFormLabel(m_buildForm, m_exportTargetEdit, tr("Empty export directory"));
    setFormLabel(m_buildForm, m_cmakeExecutableEdit, tr("CMake executable"));
    setFormLabel(m_buildForm, m_configureArgumentsEdit, tr("Configure arguments"));
    m_buildProjectButton->setText(tr("Build"));
    m_exportProjectButton->setText(tr("Export"));
    m_toolbarBuildAction->setText(tr("Build"));
    m_toolbarExportAction->setText(tr("Export"));
    m_buildLog->setPlaceholderText(tr("Configure, build, and export output appears here."));

    statusBar()->clearMessage();
    for (const auto &node : m_document.nodes) {
        if (auto *item = m_scene->nodeItem(node.id))
            item->refreshToolTip();
    }
    m_scene->update();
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
    if (clearCompiledPlan) {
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
        statusBar()->showMessage(reason);
        if (m_v2View) {
            m_v2View->setOperationStatus(reason);
        }
    }
    updateModePermissions();
}

void MainWindow::cancelGeneration()
{
    if (m_v2Mode && !m_reviewRegenerating) {
        m_v2ActiveGeneration.reset();
        updateV2BlueprintWatcher();
    }
    m_generationController->cancel();
    updateGenerationUi();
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
        && normalizedProjectDirectory(m_workspacePathEdit->text().trimmed()) == session.workspace;
    if (!stateMatches) {
        reason = tr("The Blueprint v2 context changed. Acceptance is disabled.");
    } else if (!verifyV2DiskBlueprintUnchanged(session.directory, session.sourceText, session.sourceSha256, &reason)) {
    } else if (!validateV2OutputPath(session.workspace, /*mustExist=*/true, session.directory, session.canonicalDirectory,
                                     tr("Generated workspace"), &reason)) {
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

void MainWindow::startGeneration(ProjectScaffolder::Mode mode)
{
    if (m_v2Mode) {
        if (mode != ProjectScaffolder::Mode::LinearRuntime)
            return;
        if (!m_generateAction->isEnabled())
            return;
        if (!m_v2Operation.isEmpty() || m_v2Dialog || m_reviewDialog
            || m_generationController->state() == GenerationController::State::Generating)
            return;
        if (m_v2Uncertain) {
            const QString message = tr("Save outcome unknown. Inspect the file and explicitly reload before generating.");
            m_v2LastGenerationError = message;
            statusBar()->showMessage(message);
            m_v2View->setOperationStatus(message);
            updateGenerationUi();
            return;
        }
        if (isV2SemanticModified()) {
            const QString message = tr("Save Blueprint v2 semantic changes before generating.");
            m_v2LastGenerationError = message;
            statusBar()->showMessage(message);
            m_v2View->setOperationStatus(message);
            updateGenerationUi();
            return;
        }
        if (!canUseV2BuildExport()) {
            const QString message = m_v2CompileError.isEmpty()
                ? tr("Blueprint v2 cannot generate until compilation succeeds.")
                : tr("Blueprint v2 cannot generate: %1").arg(m_v2CompileError);
            m_v2LastGenerationError = message;
            statusBar()->showMessage(message);
            m_v2View->setOperationStatus(message);
            updateGenerationUi();
            return;
        }
        const auto compiled = *m_v2CompileContext;
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText, compiled.sourceSha256, &diskError)) {
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        const QString nodeId = selectedV2NodeId();
        if (nodeId.isEmpty())
            return;
        const QString workspace = m_workspacePathEdit->text().trimmed();
        QString pathError;
        if (!validateV2OutputPath(workspace, /*mustExist=*/true, compiled.directory, compiled.canonicalDirectory,
                                  tr("Generated workspace"), &pathError)) {
            m_v2LastGenerationError = pathError;
            statusBar()->showMessage(pathError);
            m_v2View->setOperationStatus(pathError);
            updateGenerationUi();
            return;
        }
        m_v2LastGenerationError.clear();
        m_v2View->setOperationStatus({});
        m_generationNodeId = nodeId;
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
        m_v2ActiveGeneration = session;
        updateV2BlueprintWatcher();

        QSettings settings;
        QPointer<MainWindow> owner(this);
        auto contextGuard = [owner, session](QString *error) -> bool {
            if (!owner) {
                if (error) *error = MainWindow::tr("The Blueprint v2 window is no longer available.");
                return false;
            }
            return owner->verifyV2SessionContext(session, error, /*invalidateOnFailure=*/true);
        };
        const bool started = m_generationController->startRuntime(
            m_generationSnapshot, m_generationNodeId, workspace, AiProviderSettings::load(settings),
            std::move(contextGuard));
        if (!started) {
            m_v2ActiveGeneration.reset();
            updateV2BlueprintWatcher();
        }
        updateGenerationUi();
        return;
    }
    const QAction *action = mode == ProjectScaffolder::Mode::LinearRuntime
        ? m_generateAction : m_generateLegacyAction;
    if (!action->isEnabled())
        return;
    m_generationNodeId = selectedNodeId();
    // Capture before start(): injected clients may complete synchronously.
    m_generationSnapshot = m_document;
    QSettings settings;
    if (mode == ProjectScaffolder::Mode::LinearRuntime)
        m_generationController->startRuntime(m_generationSnapshot, m_generationNodeId,
                                             m_workspacePathEdit->text().trimmed(),
                                             AiProviderSettings::load(settings));
    else
        m_generationController->start(m_generationSnapshot, m_generationNodeId,
                                     m_workspacePathEdit->text().trimmed(),
                                     AiProviderSettings::load(settings));
    updateGenerationUi();
}

void MainWindow::openReviewDialog(const BlueprintDocument &snapshot,
                                  const QString &workspace,
                                  ProjectScaffolder::Mode mode,
                                  ReviewSession session,
                                  std::optional<V2GenerationSession> v2Session)
{
    const bool isV2 = v2Session.has_value();
    QPointer<MainWindow> owner(this);

    CandidateReviewDialog::ReviewIntegration integration;
    integration.session = std::move(session);
    integration.regenerate = [owner, snapshot, workspace, mode, isV2](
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

        GenerationController::ContextGuard contextGuard;
        if (isV2) {
            if (!owner->m_v2Mode || !owner->m_v2ReviewContext.has_value()
                || !owner->m_v2Operation.isEmpty() || owner->m_v2Dialog) {
                if (error) {
                    *error = MainWindow::tr("The Blueprint v2 context changed. Regeneration is disabled.");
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
            contextGuard = [owner, activeReview](QString *guardError) -> bool {
                if (!owner) {
                    if (guardError) {
                        *guardError = MainWindow::tr("The Blueprint v2 window is no longer available.");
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
        } else {
            const QString expectedIdentity = schema1ReviewSourceIdentity(snapshot);
            const QString expectedWorkspace = normalizedProjectDirectory(workspace);
            if (owner->m_v2Mode
                || normalizedProjectDirectory(owner->m_workspacePathEdit->text().trimmed())
                       != expectedWorkspace
                || schema1ReviewSourceIdentity(owner->m_document) != expectedIdentity) {
                if (error) {
                    *error = MainWindow::tr("The blueprint or workspace changed. Regeneration is disabled.");
                }
                owner->m_reviewDialog->invalidateContext();
                return false;
            }
            contextGuard = [owner, expectedWorkspace, expectedIdentity](QString *guardError) -> bool {
                if (!owner || !owner->m_reviewDialog || owner->m_v2Mode
                    || normalizedProjectDirectory(owner->m_workspacePathEdit->text().trimmed())
                           != expectedWorkspace
                    || schema1ReviewSourceIdentity(owner->m_document) != expectedIdentity) {
                    if (guardError) {
                        *guardError = MainWindow::tr("The blueprint or workspace changed. Regeneration is disabled.");
                    }
                    if (owner && owner->m_reviewDialog) {
                        owner->m_reviewDialog->invalidateContext();
                    }
                    return false;
                }
                return true;
            };
        }

        owner->m_reviewRegenerating = true;
        QSettings settings;
        const bool started = owner->m_generationController->regenerate(
            snapshot, workspace, AiProviderSettings::load(settings), mode,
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

    CandidateReviewDialog *dialog = nullptr;
    if (v2Session) {
        m_v2ReviewContext = *v2Session;
        const auto activeV2 = *v2Session;
        auto reviewGuard = [owner, activeV2](QString *error) -> bool {
            if (!owner) {
                if (error) {
                    *error = MainWindow::tr("The Blueprint v2 window is no longer available.");
                }
                return false;
            }
            return owner->verifyV2SessionContext(activeV2, error, /*invalidateOnFailure=*/true);
        };
        dialog = new CandidateReviewDialog(snapshot, workspace, std::move(integration),
                                           this, mode, std::move(reviewGuard));
        updateV2BlueprintWatcher();
    } else {
        dialog = new CandidateReviewDialog(snapshot, workspace, std::move(integration),
                                           this, mode);
    }

    m_reviewDialog = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::ApplicationModal);
    connect(dialog, &QObject::destroyed, this, [this, dialog] {
        if (m_reviewDialog == dialog) {
            if (m_reviewRegenerating) {
                m_reviewRegenerating = false;
                m_generationController->cancel();
            }
            m_reviewDialog = nullptr;
            if (m_v2ReviewContext) {
                m_v2ReviewContext.reset();
                updateV2BlueprintWatcher();
            }
        }
        updateGenerationUi();
    });
    dialog->show();
    updateGenerationUi();
}

void MainWindow::resumeReview()
{
    if (m_v2Mode) {
        if (!m_v2Operation.isEmpty() || m_v2Dialog || m_reviewDialog
            || m_generationController->state() == GenerationController::State::Generating) {
            return;
        }
        const auto failV2 = [this](const QString &message) {
            m_v2LastGenerationError = message;
            statusBar()->showMessage(message);
            if (m_v2View) {
                m_v2View->setOperationStatus(message);
            }
            updateGenerationUi();
        };
        if (m_v2Uncertain) {
            failV2(tr("Save outcome unknown. Inspect the file and explicitly reload before resuming review."));
            return;
        }
        if (isV2SemanticModified()) {
            failV2(tr("Save Blueprint v2 semantic changes before resuming review."));
            return;
        }
        if (!canUseV2BuildExport()) {
            const QString message = m_v2CompileError.isEmpty()
                ? tr("Blueprint v2 cannot resume review until compilation succeeds.")
                : tr("Blueprint v2 cannot resume review: %1").arg(m_v2CompileError);
            failV2(message);
            return;
        }
        const auto compiled = *m_v2CompileContext;
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(compiled.directory, compiled.sourceText,
                                            compiled.sourceSha256, &diskError)) {
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        const QString nodeId = selectedV2NodeId();
        if (nodeId.isEmpty()) {
            return;
        }
        const QString workspace = m_workspacePathEdit->text().trimmed();
        QString pathError;
        if (!validateV2OutputPath(workspace, /*mustExist=*/true, compiled.directory,
                                  compiled.canonicalDirectory, tr("Generated workspace"), &pathError)) {
            failV2(pathError);
            return;
        }
        QString workspaceError;
        if (!verifyV2GeneratedWorkspace(workspace, compiled.document, &workspaceError)) {
            failV2(workspaceError);
            return;
        }
        QString loadError;
        auto loaded = ReviewStore::loadLatest(workspace, nodeId, &loadError);
        if (!loaded) {
            failV2(loadError.isEmpty()
                       ? tr("No saved review found for the selected node in this workspace.")
                       : tr("Cannot open saved review: %1").arg(loadError));
            return;
        }
        const QString expectedIdentity = v2ReviewSourceIdentity(
            compiled.sourceSha256, compiled.documentSha256,
            compiled.coreIrSha256, compiled.unitIrSha256);
        if (loaded->versions.isEmpty() || loaded->sourceIdentity != expectedIdentity) {
            failV2(tr("Saved review does not match the current Blueprint v2 source."));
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

        m_v2LastGenerationError.clear();
        if (m_v2View) {
            m_v2View->setOperationStatus({});
        }
        m_generationNodeId = nodeId;
        m_generationSnapshot = compiled.document;
        openReviewDialog(m_generationSnapshot, workspace, ProjectScaffolder::Mode::LinearRuntime,
                         std::move(*loaded), session);
        return;
    }

    if (m_reviewDialog
        || m_generationController->state() == GenerationController::State::Generating) {
        return;
    }
    const auto failSchema1 = [this](const QString &message) {
        statusBar()->showMessage(message);
        m_generationStatus->setText(message);
    };
    const QString nodeId = selectedNodeId();
    if (nodeId.isEmpty()) {
        return;
    }
    const QString workspace = m_workspacePathEdit->text().trimmed();
    if (workspace.isEmpty() || !QFileInfo(workspace).isDir()) {
        failSchema1(tr("Select an existing workspace directory before resuming a review."));
        return;
    }
    QString loadError;
    auto loaded = ReviewStore::loadLatest(workspace, nodeId, &loadError);
    if (!loaded) {
        failSchema1(loadError.isEmpty()
                        ? tr("No saved review found for the selected node in this workspace.")
                        : tr("Cannot open saved review: %1").arg(loadError));
        return;
    }
    QJsonObject manifest;
    QString manifestError;
    if (!WorkspaceIo::loadManifest(workspace, manifest, &manifestError)) {
        failSchema1(tr("Cannot open saved review: %1").arg(manifestError));
        return;
    }
    if (loaded->versions.isEmpty()) {
        failSchema1(tr("Saved review does not match the current blueprint."));
        return;
    }
    const QString currentDigest = sortedBlueprintSha256(m_document);
    const QString currentIdentity = schema1ReviewSourceIdentity(m_document);
    if ((!loaded->sourceIdentity.isEmpty() && loaded->sourceIdentity != currentIdentity)
        || (!loaded->blueprintSha256.isEmpty() && loaded->blueprintSha256 != currentDigest)
        || manifest.value(QStringLiteral("blueprintSha256")).toString() != currentDigest) {
        failSchema1(tr("Saved review does not match the current blueprint."));
        return;
    }
    const ProjectScaffolder::Mode mode = manifest.value(QStringLiteral("version")).toInt() == 2
        ? ProjectScaffolder::Mode::LinearRuntime
        : ProjectScaffolder::Mode::ModulesOnly;
    m_generationNodeId = nodeId;
    m_generationSnapshot = m_document;
    openReviewDialog(m_generationSnapshot, workspace, mode, std::move(*loaded), std::nullopt);
}

void MainWindow::invalidateGenerationContext()
{
    if (m_v2Mode) {
        m_v2LastGenerationError.clear();
        const QString currentWorkspace = normalizedProjectDirectory(m_workspacePathEdit->text().trimmed());
        const bool activeMatches = !m_v2ActiveGeneration || m_v2ActiveGeneration->workspace == currentWorkspace;
        const bool reviewMatches = !m_v2ReviewContext || m_v2ReviewContext->workspace == currentWorkspace;
        if (!activeMatches || !reviewMatches) {
            invalidateV2GenerationContext({}, /*clearCompiledPlan=*/false, /*showFeedback=*/false);
            return;
        }
        updateGenerationUi();
        return;
    }
    m_generationController->invalidateContext(m_document, m_workspacePathEdit->text().trimmed());
    if (m_reviewDialog)
        m_reviewDialog->invalidateContext();
    updateGenerationUi();
}

void MainWindow::updateGenerationUi()
{
    if (!m_generationController)
        return;
    if (m_v2Mode) {
        const auto state = m_generationController->state();
        const bool busy = !m_v2Operation.isEmpty() || m_v2Dialog != nullptr;
        const bool compiledReady = canUseV2BuildExport();
        const QString selectedId = compiledReady ? selectedV2NodeId() : QString();
        bool runtimeGeneratable = false;
        if (compiledReady && !selectedId.isEmpty()) {
            for (const auto &node : m_v2CompileContext->document.nodes) {
                if (node.id == selectedId) {
                    runtimeGeneratable = node.type == NodeType::LogicModule || node.type == NodeType::UiPage;
                    break;
                }
            }
        }
        const bool canStart = compiledReady && !busy
            && state != GenerationController::State::Generating && !m_reviewDialog;
        m_generateAction->setEnabled(runtimeGeneratable && canStart);
        m_generateLegacyAction->setEnabled(false);
        m_cancelGenerationAction->setEnabled(state == GenerationController::State::Generating);
        m_resumeReviewAction->setEnabled(
            runtimeGeneratable && canStart && !m_workspacePathEdit->text().trimmed().isEmpty());

        QString status;
        QString tooltip;
        if (m_v2Uncertain) {
            status = tr("Blueprint v2: Reload required before generating");
        } else if (isV2SemanticModified()) {
            status = tr("Blueprint v2: Save changes before generating");
        } else if (m_v2CompileState == V2CompileState::Compiling) {
            status = tr("Blueprint v2: Checking generation capability…");
        } else if (!compiledReady) {
            status = m_v2CompileErrorCode.isEmpty()
                ? tr("Blueprint v2: Generation unavailable")
                : tr("Blueprint v2: Generation unavailable (%1)").arg(m_v2CompileErrorCode);
            tooltip = m_v2CompileError;
        } else if (!m_v2LastGenerationError.isEmpty() && state != GenerationController::State::Generating) {
            status = tr("Failed: %1").arg(m_v2LastGenerationError);
            tooltip = m_v2LastGenerationError;
        } else {
            switch (state) {
            case GenerationController::State::Idle:
                status = runtimeGeneratable
                    ? tr("Ready to generate")
                    : tr("Blueprint v2 ready — select a LogicModule or UiPage node");
                break;
            case GenerationController::State::Generating: status = tr("Generating"); break;
            case GenerationController::State::Success: status = tr("Success — review candidates"); break;
            case GenerationController::State::Failed:
                status = tr("Failed: %1").arg(m_generationController->errorMessage()); break;
            case GenerationController::State::Cancelled: status = tr("Cancelled"); break;
            }
            if (!m_generationNodeId.isEmpty() && state != GenerationController::State::Idle) {
                status = tr("%1: %2").arg(m_generationNodeId, status);
            }
        }
        m_generationStatus->setText(status);
        m_generationStatus->setToolTip(tooltip);
        return;
    }
    m_generationStatus->setToolTip({});
    const auto state = m_generationController->state();
    bool runtimeGeneratable = false;
    bool legacyGeneratable = false;
    const QString id = selectedNodeId();
    if (m_scene->selectedItems().size() == 1) {
        for (const auto &node : m_document.nodes) {
            if (node.id == id) {
                runtimeGeneratable = node.type == NodeType::LogicModule || node.type == NodeType::UiPage;
                legacyGeneratable = runtimeGeneratable || node.type == NodeType::Decision;
            }
        }
    }
    const bool canStart = state != GenerationController::State::Generating && !m_reviewDialog;
    m_generateAction->setEnabled(runtimeGeneratable && canStart);
    m_generateLegacyAction->setEnabled(legacyGeneratable && canStart);
    m_cancelGenerationAction->setEnabled(state == GenerationController::State::Generating);
    m_resumeReviewAction->setEnabled(
        legacyGeneratable && canStart && !m_workspacePathEdit->text().trimmed().isEmpty());
    QString status;
    switch (state) {
    case GenerationController::State::Idle: status = tr("Ready to generate"); break;
    case GenerationController::State::Generating: status = tr("Generating"); break;
    case GenerationController::State::Success: status = tr("Success — review candidates"); break;
    case GenerationController::State::Failed:
        status = tr("Failed: %1").arg(m_generationController->errorMessage()); break;
    case GenerationController::State::Cancelled: status = tr("Cancelled"); break;
    }
    m_generationStatus->setText(m_generationNodeId.isEmpty() ? status
        : tr("%1: %2").arg(m_generationNodeId, status));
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
    const QString path = m_workspacePathEdit->text().trimmed();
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
        ? inputBeforeDialog.trimmed() : activePath;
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

bool MainWindow::prepareWorkspaceOperation()
{
    const bool inV2 = m_v2Mode;
    if (inV2 && !canUseV2BuildExport()) return false;
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    const auto current = [this, inV2, epoch, v2DocEpoch, v2Semantic] {
        if (m_v2Mode != inV2 || m_projectEpoch != epoch) return false;
        if (inV2) return m_v2DocumentEpoch == v2DocEpoch && m_v2SemanticEpoch == v2Semantic && canUseV2BuildExport();
        return true;
    };
    m_workspaceOperationPreflightActive = true;
    const auto cleanup = qScopeGuard([this] {
        m_workspaceOperationPreflightActive = false;
        m_workspaceOperationMousePressPending = false;
        m_deferredWorkspaceEdit = false;
    });
    const QString target = m_workspacePathEdit->text().trimmed();
    if (inV2) {
        QString pathError;
        if (!validateV2OutputPath(target, /*mustExist=*/true, m_v2CompileContext->directory,
                                  m_v2CompileContext->canonicalDirectory, tr("Generated workspace"), &pathError)) {
            appendBuildLog(pathError + QLatin1Char('\n'));
            statusBar()->showMessage(pathError);
            m_v2View->setOperationStatus(pathError);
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

void MainWindow::startBuild()
{
    const bool inV2 = m_v2Mode;
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    if (!prepareWorkspaceOperation()) return;
    BuildRequest request;
    const QString workspace = m_workspacePathEdit->text().trimmed();
    request.buildDirectory = m_buildDirectoryEdit->text().trimmed();
    if (workspace.isEmpty() || request.buildDirectory.isEmpty()) {
        appendBuildLog(tr("Build request rejected: workspace and build paths must not be empty.\n"));
        return;
    }
    if (inV2) {
        if (!m_v2Mode || m_projectEpoch != epoch || m_v2DocumentEpoch != v2DocEpoch
            || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())
            return;
        QString pathError;
        if (!validateV2OutputPath(workspace, /*mustExist=*/true, m_v2CompileContext->directory,
                                  m_v2CompileContext->canonicalDirectory, tr("Generated workspace"), &pathError)
            || !validateV2OutputPath(request.buildDirectory, /*mustExist=*/false, m_v2CompileContext->directory,
                                     m_v2CompileContext->canonicalDirectory, tr("Build directory"), &pathError)) {
            appendBuildLog(tr("Build request rejected: %1\n").arg(pathError));
            statusBar()->showMessage(pathError);
            m_v2View->setOperationStatus(pathError);
            return;
        }
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory, m_v2CompileContext->sourceText,
                                            m_v2CompileContext->sourceSha256, &diskError)) {
            appendBuildLog(tr("Build request rejected: %1\n").arg(diskError));
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        if (!verifyV2GeneratedWorkspace(workspace, m_v2CompileContext->document, &pathError)) {
            appendBuildLog(tr("Build request rejected: %1\n").arg(pathError));
            statusBar()->showMessage(pathError);
            m_v2View->setOperationStatus(pathError);
            return;
        }
        m_v2View->setOperationStatus({});
    }
    request.sourceDirectory = QDir(workspace)
                                  .filePath(QStringLiteral("generated-project"));
    request.cmakeExecutable = m_cmakeExecutableEdit->text().trimmed();
    request.configureArguments = QProcess::splitCommand(m_configureArgumentsEdit->text());
    request.buildArguments = m_buildArguments;
    QString error;
    appendBuildLog(tr("Starting configure for %1\n").arg(request.sourceDirectory));
    m_buildProjectButton->setEnabled(false);
    m_toolbarBuildAction->setEnabled(false);
    if (m_v2Mode != inV2 || m_projectEpoch != epoch
        || (inV2 && (m_v2DocumentEpoch != v2DocEpoch || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport()))) {
        updateModePermissions();
        return;
    }
    if (!m_buildService->start(request, &error)) {
        updateModePermissions();
        appendBuildLog(tr("Build request rejected: %1\n").arg(error));
        return;
    }
}

void MainWindow::exportProject()
{
    const bool inV2 = m_v2Mode;
    const quint64 epoch = m_projectEpoch;
    const quint64 v2DocEpoch = m_v2DocumentEpoch;
    const quint64 v2Semantic = m_v2SemanticEpoch;
    if (!prepareWorkspaceOperation()) return;
    const QString workspace = m_workspacePathEdit->text().trimmed();
    const QString exportTarget = m_exportTargetEdit->text().trimmed();
    if (inV2) {
        if (!m_v2Mode || m_projectEpoch != epoch || m_v2DocumentEpoch != v2DocEpoch
            || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())
            return;
        QString pathError;
        if (!validateV2OutputPath(workspace, /*mustExist=*/true, m_v2CompileContext->directory,
                                  m_v2CompileContext->canonicalDirectory, tr("Generated workspace"), &pathError)
            || !validateV2OutputPath(exportTarget, /*mustExist=*/true, m_v2CompileContext->directory,
                                     m_v2CompileContext->canonicalDirectory, tr("Export directory"), &pathError)) {
            appendBuildLog(tr("Export failed: %1\n").arg(pathError));
            statusBar()->showMessage(pathError);
            m_v2View->setOperationStatus(pathError);
            return;
        }
        QString diskError;
        if (!verifyV2DiskBlueprintUnchanged(m_v2CompileContext->directory, m_v2CompileContext->sourceText,
                                            m_v2CompileContext->sourceSha256, &diskError)) {
            appendBuildLog(tr("Export failed: %1\n").arg(diskError));
            invalidateV2GenerationContext(diskError, /*clearCompiledPlan=*/true, /*showFeedback=*/true);
            return;
        }
        if (!verifyV2GeneratedWorkspace(workspace, m_v2CompileContext->document, &pathError)) {
            appendBuildLog(tr("Export failed: %1\n").arg(pathError));
            statusBar()->showMessage(pathError);
            m_v2View->setOperationStatus(pathError);
            return;
        }
    }
    QString error;
    if (m_v2Mode != inV2 || m_projectEpoch != epoch
        || (inV2 && (m_v2DocumentEpoch != v2DocEpoch || m_v2SemanticEpoch != v2Semantic || !canUseV2BuildExport())))
        return;
    if (ProjectExporter::exportProject(workspace, exportTarget, &error)) {
        if (inV2) m_v2View->setOperationStatus({});
        appendBuildLog(tr("Export finished successfully.\n"));
        return;
    }
    appendBuildLog(tr("Export failed: %1\n").arg(error));
}

void MainWindow::resetWindowLayout()
{
    if (!m_workspaceBrowser->requestCanDiscardChanges()) return;
    const QScopedValueRollback<bool> suppressLayoutDirty(m_suppressV2LayoutDirty, true);
    m_workspaceDock->hide();
    m_workspaceDock->setFloating(false);
    removeDockWidget(m_workspaceDock);
    addDockWidget(Qt::BottomDockWidgetArea, m_workspaceDock, Qt::Vertical);
    m_workspaceDock->hide();
    for (QDockWidget *dock : {m_propertiesDock, m_buildDock}) {
        dock->setFloating(false);
        removeDockWidget(dock);
    }
    addDockWidget(Qt::RightDockWidgetArea, m_propertiesDock);
    addDockWidget(Qt::BottomDockWidgetArea, m_buildDock);
    m_propertiesDock->setVisible(!m_v2Mode);
    m_buildDock->setVisible(!m_v2Mode || canUseV2BuildExport());
    resizeDocks({m_propertiesDock}, {340}, Qt::Horizontal);
    resizeDocks({m_buildDock}, {260}, Qt::Vertical);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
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
    m_buildLog->moveCursor(QTextCursor::End);
    m_buildLog->insertPlainText(text);
    m_buildLog->moveCursor(QTextCursor::End);
}

void MainWindow::showCanvasContextMenu(QGraphicsItem *target, const QPoint &screenPosition,
                                       const QPointF &scenePosition)
{
    if (m_v2Mode) return;
    // The scene already made the clicked object the current one, so every entry can keep
    // reusing the shared actions: Delete acts on the selection, Edit on the clicked node.
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("canvasContextMenu"));
    if (auto *node = dynamic_cast<NodeItem *>(target)) {
        const QString nodeId = node->nodeId();
        QAction *editAction = menu.addAction(tr("Edit node"));
        editAction->setObjectName(QStringLiteral("contextEditNodeAction"));
        connect(editAction, &QAction::triggered, this, [this, nodeId] { editNodeFromCanvas(nodeId); });
        menu.addAction(m_generateAction);
        menu.addAction(m_generateLegacyAction);
        menu.addSeparator();
        menu.addAction(m_deleteAction);
    } else if (dynamic_cast<EdgeItem *>(target)) {
        menu.addAction(m_deleteAction);
    } else {
        QMenu *addNodeMenu = menu.addMenu(tr("Add node"));
        addNodeMenu->setObjectName(QStringLiteral("canvasAddNodeMenu"));
        for (const NodeType type : blueprintNodeTypes()) {
            QAction *action = addNodeMenu->addAction(nodeTypeDisplayName(type));
            connect(action, &QAction::triggered, this,
                    [this, type, scenePosition] { addNodeOfTypeAt(type, scenePosition); });
        }
        menu.addSeparator();
        menu.addAction(m_selectAllAction);
        menu.addAction(m_fitViewAction);
        menu.addAction(m_resetViewAction);
    }
    menu.exec(screenPosition);
}

void MainWindow::editNodeFromCanvas(const QString &nodeId)
{
    if (m_v2Mode) return;
    const auto iterator = std::find_if(m_document.nodes.cbegin(), m_document.nodes.cend(),
                                       [&nodeId](const BlueprintNode &node) {
                                           return node.id == nodeId;
                                       });
    if (iterator == m_document.nodes.cend()) {
        return;
    }

    m_scene->clearSelection();
    if (NodeItem *item = m_scene->nodeItem(nodeId)) {
        item->setSelected(true);
    }
    const quint64 epoch = m_projectEpoch;
    NodeEditDialog dialog(*iterator, this);
    if (dialog.exec() == QDialog::Accepted && !m_v2Mode && m_projectEpoch == epoch) {
        m_scene->editNode(nodeId, dialog.node());
        statusBar()->clearMessage();
    }
}

void MainWindow::applyProperties()
{
    if (m_v2Mode) return;
    const QString id = selectedNodeId();
    if (!id.isEmpty()) {
        BlueprintNode updated;
        for (const BlueprintNode &node : m_document.nodes) {
            if (node.id == id) {
                updated = node;
                break;
            }
        }
        m_nodePropertiesEditor->applyTo(&updated);
        m_scene->editNode(id, updated);
        statusBar()->clearMessage();
    }
}

void MainWindow::cancelConnection()
{
    m_scene->cancelConnection();
    statusBar()->clearMessage();
}

void MainWindow::updatePropertyEditor()
{
    m_manageExternalCodeButton->hide();
    const QString id = selectedNodeId();
    const bool editable = !m_v2Mode && !id.isEmpty();
    m_nodePropertiesEditor->setEditorEnabled(editable);
    m_applyPropertiesButton->setEnabled(editable);
    if (!editable) {
        m_nodePropertiesEditor->clear();
        return;
    }

    for (const BlueprintNode &node : m_document.nodes) {
        if (node.id == id) {
            m_nodePropertiesEditor->setNode(node);
            m_manageExternalCodeButton->setVisible(node.type == NodeType::ExternalCode);
            return;
        }
    }
}

void MainWindow::invalidateExternalCodeContext()
{
    if (!m_externalCodeDialog) return;
    const auto dialog = m_externalCodeDialog;
    QObject::disconnect(dialog, nullptr, this, nullptr);
    m_externalCodeDialog = nullptr;
    dialog->invalidateContext();
}

void MainWindow::showExternalCodeManagement()
{
    if (m_v2Mode) return;
    const QString id = selectedNodeId();
    const auto it = std::find_if(m_document.nodes.cbegin(), m_document.nodes.cend(),
                               [&id](const BlueprintNode &node) { return node.id == id; });
    if (it == m_document.nodes.cend() || it->type != NodeType::ExternalCode) return;
    BlueprintNode draft = *it;
    m_nodePropertiesEditor->applyTo(&draft);
    if (draft != *it) {
        QPointer<QMessageBox> prompt(new QMessageBox(QMessageBox::Information, tr("Apply external contract first"),
                           tr("Apply the inspector changes before managing external code. Imports bind only to the applied contract."),
                           QMessageBox::Ok, this));
        prompt->setTextFormat(Qt::PlainText);
        prompt->exec();
        if (prompt) prompt->deleteLater();
        return;
    }
    if (m_externalCodeDialog) {
        m_externalCodeDialog->show();
        m_externalCodeDialog->raise();
        return;
    }
    const BlueprintDocument snapshot = m_document;
    const BlueprintNode node = *it;
    const QString workspaceText = m_workspacePathEdit->text();
    const QString workspace = workspaceText.trimmed().isEmpty() ? QString() : QDir::cleanPath(workspaceText.trimmed());
    const quint64 epoch = m_projectEpoch;
    QPointer<MainWindow> owner(this);
    auto current = [owner, snapshot, node, workspaceText, epoch] {
        return owner && owner->m_projectEpoch == epoch && owner->m_document == snapshot
               && owner->selectedNodeId() == node.id && owner->m_workspacePathEdit->text() == workspaceText;
    };
    auto writable = [owner, current, node] {
        if (!current()) return false;
        BlueprintNode draft = node;
        owner->m_nodePropertiesEditor->applyTo(&draft);
        return draft == node && owner->m_generationController->state() != GenerationController::State::Generating
               && !owner->m_reviewDialog && !owner->m_buildService->isRunning();
    };
    auto *dialog = new ExternalCodeDialog(node, workspace, current, writable, this);
    m_externalCodeDialog = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QObject::destroyed, this, [this, dialog] {
        if (m_externalCodeDialog == dialog) m_externalCodeDialog = nullptr;
    });
    dialog->show();
}

QString MainWindow::selectedNodeId() const
{
    QString selectedId;
    for (QGraphicsItem *item : m_scene->selectedItems()) {
        if (auto *node = dynamic_cast<NodeItem *>(item)) {
            if (!selectedId.isEmpty()) {
                return {};
            }
            selectedId = node->nodeId();
        }
    }
    return selectedId;
}
