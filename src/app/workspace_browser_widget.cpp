#include "app/workspace_browser_widget.h"
#include "app/plain_line_breaks.h"
#include "ui/theme.h"
#include <QDir>
#include <QDirIterator>
#include <QCryptographicHash>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStyle>
#include <QStringDecoder>
#include <QTextDocument>
#include <QTreeView>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace {
QString sourceText(const QPlainTextEdit *editor)
{
    // Plain text substitutes NBSP and Unicode separators. Preserve the raw characters;
    // only Qt's structural paragraph boundaries use our separately tracked line endings.
    QString text = editor->document()->toRawText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    return text;
}

QString insertedLineEnding(const QStringList &endings, qsizetype index)
{
    // A literal U+2029 or frame delimiter is file content, not a newline style.
    auto isNewline = [](const QString &s) { return s == "\n" || s == "\r\n" || s == "\r"; };
    for (qsizetype i = index; i < endings.size(); ++i)
        if (isNewline(endings.at(i))) return endings.at(i);
    for (qsizetype i = index; i > 0; --i)
        if (isNewline(endings.at(i - 1))) return endings.at(i - 1);
    return QStringLiteral("\n");
}
}

WorkspaceBrowserWidget::WorkspaceBrowserWidget(QWidget *parent) : QWidget(parent)
{
    setObjectName("workspaceBrowser");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(EditorTheme::SpaceMedium, EditorTheme::SpaceMedium, EditorTheme::SpaceMedium, EditorTheme::SpaceMedium);
    layout->setSpacing(EditorTheme::SpaceMedium);
    auto *actions = new QHBoxLayout;
    m_refresh = new QPushButton(this); m_refresh->setObjectName("workspaceRefreshButton");
    m_save = new QPushButton(this); m_save->setObjectName("workspaceSaveButton");
    actions->addWidget(m_refresh); actions->addWidget(m_save); actions->addStretch();
    layout->addLayout(actions);
    auto *splitter = new QSplitter(this);
    m_tree = new QTreeView(splitter); m_tree->setObjectName("workspaceFileTree");
    m_model = new QStandardItemModel(this); m_tree->setModel(m_model); m_tree->setHeaderHidden(true);
    m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto *previewArea = new QWidget(splitter);
    auto *previewLayout = new QVBoxLayout(previewArea); previewLayout->setContentsMargins(0, 0, 0, 0);
    m_path = new QLabel(previewArea); m_path->setObjectName("workspaceCurrentPath"); m_path->setTextFormat(Qt::PlainText);
    m_path->setTextInteractionFlags(Qt::TextSelectableByMouse); m_path->setWordWrap(true);
    m_preview = new QPlainTextEdit(previewArea); m_preview->setObjectName("workspacePreview");
    m_preview->setReadOnly(true); m_preview->setFont(EditorTheme::codeFont());
    new PlainLineBreaks(m_preview);
    previewLayout->addWidget(m_path); previewLayout->addWidget(m_preview);
    splitter->setStretchFactor(1, 1); layout->addWidget(splitter, 1);
    m_statusLabel = new QLabel(this); m_statusLabel->setObjectName("workspaceBrowserStatus");
    m_statusLabel->setWordWrap(true); m_statusLabel->setTextFormat(Qt::PlainText); layout->addWidget(m_statusLabel);
    connect(m_refresh, &QPushButton::clicked, this, &WorkspaceBrowserWidget::refresh);
    connect(m_save, &QPushButton::clicked, this, &WorkspaceBrowserWidget::saveCurrentFile);
    connect(m_preview->document(), &QTextDocument::modificationChanged, this, [this] { retranslateUi(); });
    // contentsChange runs after the cursor collapses and before selectionChanged.
    connect(m_preview, &QPlainTextEdit::selectionChanged, this, [this] {
        const auto cursor = m_preview->textCursor();
        m_selectionStart = cursor.selectionStart();
        m_selectionEnd = cursor.selectionEnd();
    });
    connect(m_preview->document(), &QTextDocument::undoCommandAdded, this, [this] {
        // A new command after undo discards the old redo branch.
        m_newCommand = true;
        m_lineEndingChanges.erase(m_lineEndingChanges.upperBound(m_undoSteps), m_lineEndingChanges.end());
    });
    connect(m_preview->document(), &QTextDocument::contentsChange,
            this, &WorkspaceBrowserWidget::trackTextChange);
    connect(m_tree, &QTreeView::doubleClicked, this, [this](const QModelIndex &index) {
        if (!index.data(Qt::UserRole + 2).toBool()) openFile(index.data(Qt::UserRole + 1).toString());
    });
    retranslateUi();
}
void WorkspaceBrowserWidget::setManagedWorkspace(const QString &workspace)
{
    m_managedWorkspace = workspace;
    if (m_status == Status::Missing) retranslateUi();
}
bool WorkspaceBrowserWidget::setWorkspacePath(const QString &workspace)
{
    if (workspace == m_workspace) return true;
    if (!requestCanDiscardChanges()) return false;
    m_workspace = workspace;
    return refresh();
}
bool WorkspaceBrowserWidget::refresh()
{
    if (!requestCanDiscardChanges()) return false;
    m_trackingEdits = false;
    m_model->clear(); m_preview->setReadOnly(true); m_preview->clear(); m_preview->document()->setModified(false);
    m_currentPath.clear(); m_root.clear(); m_manifest = {}; m_diskHash.clear(); m_cleanText.clear();
    m_rootIdentity.clear(); m_fileIdentity.clear();
    m_lineEndings.clear(); m_cleanLineEndings.clear(); m_observedText.clear(); m_saveError.clear();
    m_lineEndingChanges.clear();
    m_undoSteps = 0;
    m_status = Status::Missing;
    if (WorkspaceFilePolicy::rootPath(m_workspace, m_root)) {
        m_rootIdentity = WorkspaceFilePolicy::entryIdentity(m_root);
        m_manifest = WorkspaceFilePolicy::manifest(m_workspace);
        int remaining = 2000;
        const bool limited = populate(m_model->invisibleRootItem(), {}, 0, remaining);
        m_status = limited ? Status::Limited : m_model->rowCount() ? Status::Ready : Status::EmptyProject;
    }
    retranslateUi();
    return true;
}
bool WorkspaceBrowserWidget::populate(QStandardItem *parent, const QString &relative, int depth, int &remaining)
{
    QDirIterator entries(QDir(m_root).filePath(relative), QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    // The depth limit applies to this subtree. Only visited entries consume the global budget.
    if (depth >= 32) {
        if (!entries.hasNext()) return false;
        parent->setIcon(style()->standardIcon(QStyle::SP_MessageBoxWarning));
        return true;
    }
    bool limited = false;
    while (remaining > 0 && entries.hasNext()) {
        entries.next(); --remaining;
        const QString path = relative.isEmpty() ? entries.fileName() : relative + '/' + entries.fileName();
        QString absolute;
        if (WorkspaceFilePolicy::internal(path) || !WorkspaceFilePolicy::resolve(m_workspace, m_root, path, absolute)) continue;
        const QFileInfo info(absolute);
        if (!info.isDir() && !info.isFile()) continue;
        auto *item = new QStandardItem(info.fileName()); item->setEditable(false);
        item->setData(path, Qt::UserRole + 1); item->setData(info.isDir(), Qt::UserRole + 2); parent->appendRow(item);
        if (info.isDir() && populate(item, path, depth + 1, remaining)) limited = true;
    }
    parent->sortChildren(0);
    return limited || entries.hasNext();
}
void WorkspaceBrowserWidget::openFile(const QString &relative)
{
    if (relative == m_currentPath && (m_status == Status::Selected || m_status == Status::EmptyFile)) return;
    if (!requestCanDiscardChanges()) return;
    m_trackingEdits = false;
    m_preview->setReadOnly(true); m_preview->clear(); m_preview->document()->setModified(false);
    m_currentPath = relative; m_cleanText.clear(); m_diskHash.clear(); m_hadBom = false;
    m_fileIdentity.clear();
    m_lineEndings.clear(); m_cleanLineEndings.clear(); m_observedText.clear();
    m_lineEndingChanges.clear();
    m_undoSteps = 0;
    m_saveError.clear(); m_status = Status::Unsafe; m_kind = WorkspaceFilePolicy::Kind::UnknownProtected;
    QString absolute;
    if (!WorkspaceFilePolicy::internal(relative) && WorkspaceFilePolicy::resolve(m_workspace, m_root, relative, absolute)) {
        m_kind = WorkspaceFilePolicy::classify(relative, m_manifest);
        const QFileInfo info(absolute);
        const QString suffix = info.suffix().toLower();
        const QStringList supported = {"cpp", "cc", "c", "h", "hpp", "cmake", "txt", "json", "md"};
        m_status = Status::Unsupported;
        if (supported.contains(suffix)) {
            QFile file(absolute); m_status = Status::ReadError;
            if (info.isFile() && file.open(QIODevice::ReadOnly)) {
                const QByteArray bytes = file.read(WorkspaceFilePolicy::PreviewLimit + 1);
                if (file.error() == QFileDevice::NoError) {
                    m_status = Status::TooLarge;
                    if (bytes.size() <= WorkspaceFilePolicy::PreviewLimit) {
                        QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
                        const QString text = decoder.decode(bytes);
                        int controls = 0;
                        for (auto c : text) if ((c.unicode() < 32 && c != '\n' && c != '\r' && c != '\t') || c.unicode() == 127) ++controls;
                        m_status = Status::Unsupported;
                        if (!bytes.contains('\0') && !decoder.hasError() && controls == 0) {
                            m_preview->setPlainText(text);
                            m_preview->document()->setModified(false);
                            m_cleanText = sourceText(m_preview);
                            m_diskHash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
                            m_fileIdentity = WorkspaceFilePolicy::entryIdentity(absolute);
                            m_hadBom = bytes.startsWith(QByteArray::fromHex("efbbbf"));
                            for (qsizetype i = 0; i < text.size(); ++i) {
                                if (text.at(i) == '\r') {
                                    if (i + 1 < text.size() && text.at(i + 1) == '\n') {
                                        m_lineEndings.append("\r\n"); ++i;
                                    } else m_lineEndings.append("\r");
                                } else if (text.at(i) == '\n') m_lineEndings.append("\n");
                                // Qt also imports its frame delimiters as paragraph boundaries.
                                else if (text.at(i) == QChar::ParagraphSeparator
                                         || text.at(i).unicode() == 0xfdd0 || text.at(i).unicode() == 0xfdd1)
                                    m_lineEndings.append(text.at(i));
                            }
                            m_cleanLineEndings = m_lineEndings;
                            m_observedText = sourceText(m_preview);
                            m_trackingEdits = true;
                            m_preview->setReadOnly(m_readOnly || m_kind != WorkspaceFilePolicy::Kind::OrdinaryFutureEditable);
                            m_status = text.isEmpty() ? Status::EmptyFile : Status::Selected;
                        }
                    }
                }
            }
        }
    }
    retranslateUi();
}
bool WorkspaceBrowserWidget::hasUnsavedChanges() const
{
    return !m_currentPath.isEmpty() && m_preview->document()->isModified();
}
void WorkspaceBrowserWidget::setReadOnly(bool readOnly)
{
    m_readOnly = readOnly;
    m_preview->setReadOnly(readOnly || !m_trackingEdits
                           || m_kind != WorkspaceFilePolicy::Kind::OrdinaryFutureEditable);
    retranslateUi();
}
QString WorkspaceBrowserWidget::workspacePath() const { return m_workspace; }
void WorkspaceBrowserWidget::trackTextChange(int position, int charsRemoved, int charsAdded)
{
    if (!m_trackingEdits) return;
    const QString current = sourceText(m_preview);
    const auto *document = m_preview->document();
    const int previous = std::exchange(m_undoSteps, document->availableUndoSteps());
    const int step = qMax(previous, m_undoSteps);
    // Literal separators and Enter look identical in the document. Track the
    // affected line endings per Qt command, including a selected replacement.
    if (!document->isUndoRedoEnabled()) {
        // clear() and setPlainText() reset the document outside the undo stack.
        m_lineEndingChanges.clear();
        m_lineEndings = QStringList(current.count('\n'), QStringLiteral("\n"));
    } else if (m_newCommand && m_undoSteps > previous) {
        auto oldText = QStringView(m_observedText).mid(position, charsRemoved);
        auto newText = QStringView(current).mid(position, charsAdded);
        // IME updates can report an entire block, and formatting an empty
        // paragraph can report a no-op replacement without a selection.
        const int selection = m_selectionEnd - m_selectionStart;
        const int inserted = selection + charsAdded - charsRemoved;
        const int lead = m_selectionStart - position;
        const int tail = position + charsRemoved - m_selectionEnd;
        // Dragging text inside the editor reports one range that covers its old and
        // new place. The selection was replaced only if the text around it stayed.
        if (selection > 0 && lead >= 0 && tail >= 0 && inserted >= 0
            && oldText.left(lead) == newText.left(lead)
            && QStringView(m_observedText).mid(m_selectionEnd, tail)
                   == QStringView(current).mid(m_selectionStart + inserted, tail)) {
            position = m_selectionStart;
            oldText = QStringView(m_observedText).mid(position, selection);
            newText = QStringView(current).mid(position, inserted);
        } else {
            while (!oldText.isEmpty() && !newText.isEmpty() && oldText.front() == newText.front()) {
                oldText.slice(1); newText.slice(1); ++position;
            }
            while (!oldText.isEmpty() && !newText.isEmpty() && oldText.back() == newText.back()) {
                oldText.chop(1); newText.chop(1);
            }
        }
        const auto removed = oldText.count('\n'), added = newText.count('\n');
        if (removed || added) {
            const auto index = QStringView(m_observedText).left(position).count('\n');
            const auto before = m_lineEndings.mid(index, removed);
            const QStringList after(added, added ? insertedLineEnding(m_lineEndings, index) : QString());
            if (before != after) m_lineEndingChanges.insert(step, {index, before, after});
        }
    }
    m_newCommand = false;
    const auto change = m_lineEndingChanges.constFind(step);
    if (previous != m_undoSteps && change != m_lineEndingChanges.cend()) {
        const bool undo = m_undoSteps < previous;
        const auto &from = undo ? change->after : change->before;
        const auto &to = undo ? change->before : change->after;
        m_lineEndings.remove(change->index, from.size());
        if (!to.isEmpty()) {
            m_lineEndings.insert(change->index, to.size(), QString());
            std::copy(to.cbegin(), to.cend(), m_lineEndings.begin() + change->index);
        }
    }
    if (current == m_cleanText && m_lineEndings == m_cleanLineEndings)
        m_preview->document()->setModified(false);
    m_observedText = current;
    if (m_status == Status::SaveTooLarge) {
        m_status = current.isEmpty() ? Status::EmptyFile : Status::Selected;
        retranslateUi();
    }
}
void WorkspaceBrowserWidget::discardChanges()
{
    m_trackingEdits = false;
    m_preview->setPlainText(m_cleanText);
    m_lineEndings = m_cleanLineEndings;
    m_observedText = m_cleanText;
    m_lineEndingChanges.clear();
    m_undoSteps = 0;
    m_trackingEdits = true;
    m_preview->document()->setModified(false);
    m_status = m_cleanText.isEmpty() ? Status::EmptyFile : Status::Selected;
    retranslateUi();
}
bool WorkspaceBrowserWidget::requestCanDiscardChanges(std::function<void()> *deferredDiscard)
{
    if (deferredDiscard) *deferredDiscard = {};
    if (!hasUnsavedChanges()) return true;
    const auto revision = m_preview->document()->revision();
    const auto workspace = m_workspace;
    const auto file = m_currentPath;
    QMessageBox box(QMessageBox::Question, tr("Unsaved changes"),
                    tr("Save changes to %1?").arg(m_currentPath), QMessageBox::NoButton, this);
    auto *save = box.addButton(tr("Save"), QMessageBox::AcceptRole);
    auto *discard = box.addButton(tr("Discard"), QMessageBox::DestructiveRole);
    box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() == save) return saveCurrentFile();
    if (box.clickedButton() == discard) {
        if (deferredDiscard) {
            // A failed load leaves the document and undo history intact. Newer
            // edits still go through the usual transition prompt on acceptance.
            *deferredDiscard = [this, revision, workspace, file] {
                if (workspace == m_workspace && file == m_currentPath
                    && revision == m_preview->document()->revision() && hasUnsavedChanges())
                    discardChanges();
            };
        } else {
            discardChanges();
        }
        return true;
    }
    return false;
}
bool WorkspaceBrowserWidget::reloadCurrentFile()
{
    const QString relative = m_currentPath;
    const QString localText = sourceText(m_preview);
    const QString cleanText = m_cleanText;
    const QStringList lineEndings = m_lineEndings;
    const QStringList cleanLineEndings = m_cleanLineEndings;
    const QByteArray diskHash = m_diskHash;
    const QString fileIdentity = m_fileIdentity;
    const bool hadBom = m_hadBom;
    const auto kind = m_kind;
    m_preview->document()->setModified(false);
    m_currentPath.clear();
    openFile(relative);
    if (m_status == Status::Selected || m_status == Status::EmptyFile) return true;
    m_trackingEdits = false;
    m_preview->setPlainText(localText);
    m_currentPath = relative;
    m_cleanText = cleanText;
    m_lineEndings = lineEndings;
    m_cleanLineEndings = cleanLineEndings;
    m_observedText = localText;
    m_diskHash = diskHash;
    m_fileIdentity = fileIdentity;
    m_hadBom = hadBom;
    m_kind = kind;
    m_preview->setReadOnly(m_readOnly);
    m_preview->document()->setModified(true);
    m_trackingEdits = true;
    m_status = Status::ReloadFailed;
    retranslateUi();
    return false;
}
bool WorkspaceBrowserWidget::saveCurrentFile()
{
    if (m_readOnly) return false;
    if (m_kind != WorkspaceFilePolicy::Kind::OrdinaryFutureEditable || !hasUnsavedChanges()) return false;
    QString absolute;
    const auto currentManifest = WorkspaceFilePolicy::manifest(m_workspace);
    if (!WorkspaceFilePolicy::resolve(m_workspace, m_root, m_currentPath, absolute)
        || WorkspaceFilePolicy::classify(m_currentPath, currentManifest) != WorkspaceFilePolicy::Kind::OrdinaryFutureEditable
        || !QFileInfo(absolute).isFile()
        || m_rootIdentity.isEmpty() || WorkspaceFilePolicy::entryIdentity(m_root) != m_rootIdentity
        || m_fileIdentity.isEmpty() || WorkspaceFilePolicy::entryIdentity(absolute) != m_fileIdentity) {
        m_status = Status::SaveFailed; m_saveError = tr("The file or its protection status changed."); retranslateUi(); return false;
    }
    QFile source(absolute);
    if (!source.open(QIODevice::ReadOnly)) {
        m_status = Status::SaveFailed; m_saveError = source.errorString(); retranslateUi(); return false;
    }
    const QByteArray current = source.read(WorkspaceFilePolicy::PreviewLimit + 1);
    if (source.error() != QFileDevice::NoError || current.size() > WorkspaceFilePolicy::PreviewLimit) {
        m_status = Status::SaveFailed; m_saveError = tr("Cannot verify the current disk file."); retranslateUi(); return false;
    }
    source.close();
    if (QCryptographicHash::hash(current, QCryptographicHash::Sha256) != m_diskHash) {
        m_status = Status::DiskChanged; retranslateUi();
        QMessageBox box(QMessageBox::Warning, tr("File changed on disk"),
                        tr("File changed on disk. Reload and discard your changes?"), QMessageBox::NoButton, this);
        auto *reload = box.addButton(tr("Reload"), QMessageBox::AcceptRole);
        box.addButton(tr("Cancel"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() == reload) reloadCurrentFile();
        return false;
    }
    const QString currentText = sourceText(m_preview);
    QString text;
    text.reserve(currentText.size() + m_lineEndings.size());
    qsizetype newlineOrdinal = 0;
    for (qsizetype i = 0; i < currentText.size(); ++i) {
        if (currentText.at(i) != '\n') { text += currentText.at(i); continue; }
        text += m_lineEndings.value(newlineOrdinal, QStringLiteral("\n"));
        ++newlineOrdinal;
    }
    QByteArray bytes = text.toUtf8();
    if (m_hadBom) bytes.prepend(QByteArray::fromHex("efbbbf"));
    // The next open and conflict check must be able to read the exact bytes we write.
    if (bytes.size() > WorkspaceFilePolicy::PreviewLimit) {
        m_status = Status::SaveTooLarge;
        retranslateUi();
        return false;
    }
    QSaveFile target(absolute);
    if (!target.open(QIODevice::WriteOnly) || target.write(bytes) != bytes.size() || !target.commit()) {
        m_status = Status::SaveFailed; m_saveError = target.errorString(); retranslateUi(); return false;
    }
    m_diskHash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    m_fileIdentity = WorkspaceFilePolicy::entryIdentity(absolute);
    m_cleanText = sourceText(m_preview);
    m_cleanLineEndings = m_lineEndings;
    m_preview->document()->setModified(false);
    m_status = m_cleanText.isEmpty() ? Status::EmptyFile : Status::Selected;
    retranslateUi();
    return true;
}
void WorkspaceBrowserWidget::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) retranslateUi();
}
void WorkspaceBrowserWidget::retranslateUi()
{
    m_refresh->setText(tr("Refresh"));
    m_save->setText(tr("Save"));
    m_save->setEnabled(!m_readOnly && m_kind == WorkspaceFilePolicy::Kind::OrdinaryFutureEditable && hasUnsavedChanges());
    m_path->setText(m_currentPath.isEmpty() ? tr("No file selected") : m_currentPath + (hasUnsavedChanges() ? " *" : ""));
    QString status;
    switch (m_status) {
    case Status::Missing:
        status = !m_managedWorkspace.isEmpty() && m_managedWorkspace == m_workspace
            && (!QFileInfo::exists(m_workspace) || QDir(m_workspace).isEmpty())
            ? tr("The workspace will be created automatically the first time you generate project files.")
            : tr("No generated-project directory. Set an existing workspace root in Build and export.");
        break;
    case Status::EmptyProject: status = tr("The generated-project directory is empty."); break;
    case Status::Ready: status = tr("Double-click a file to open it."); break;
    case Status::Limited: status = tr("The file tree limit was reached (2,000 entries / 32 levels)."); break;
    case Status::Unsafe: status = tr("Cannot open file: missing file or unsafe workspace path. Refresh the file tree."); break;
    case Status::ReadError: status = tr("Cannot read this file."); break;
    case Status::Unsupported: status = tr("Preview is not supported for this file type or encoding. UTF-8 text is required."); break;
    case Status::TooLarge: status = tr("File is too large to preview (limit: 1 MiB)."); break;
    case Status::SaveTooLarge:
        status = tr("This draft exceeds 1 MiB in UTF-8. Shorten it or copy it to another editor. The file on disk is unchanged.");
        break;
    case Status::EmptyFile: status = !m_readOnly && m_kind == WorkspaceFilePolicy::Kind::OrdinaryFutureEditable ? tr("Empty file. Editable.") : tr("Empty file. Read-only."); break;
    case Status::SaveFailed: status = tr("Save failed: %1").arg(m_saveError); break;
    case Status::ReloadFailed: status = tr("Reload failed; local edits were kept."); break;
    case Status::DiskChanged: status = tr("File changed on disk."); break;
    case Status::Selected:
        switch (m_kind) {
        case WorkspaceFilePolicy::Kind::OrdinaryFutureEditable: status = m_readOnly ? tr("Read-only while Blueprint is open.") : tr("Editable project file."); break;
        case WorkspaceFilePolicy::Kind::ProtectedScaffold: status = tr("Read-only preview — protected scaffold / contract."); break;
        case WorkspaceFilePolicy::Kind::ExternalProtected: status = tr("Read-only preview — protected external code."); break;
        default: status = tr("Read-only preview — protection metadata is unavailable."); break;
        }
        break;
    }
    if (hasUnsavedChanges() && m_status != Status::SaveFailed && m_status != Status::SaveTooLarge && m_status != Status::DiskChanged)
        status += tr(" Modified.");
    m_statusLabel->setText(status);
}
