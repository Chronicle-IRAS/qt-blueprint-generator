#include "app/blueprint_v2_project_dialog.h"
#include "app/blueprint_v2_reader.h"
#include "workspace/workspace_file_policy.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QResource>
#include <QStringDecoder>
#include <QTimer>
#include <QUuid>

namespace {
QString suggestProjectId(const QString &name, const QString &suffix) {
    if (name.trimmed().isEmpty()) return {};
    static const QRegularExpression separators(QStringLiteral("[^a-z0-9]+"));
    QString stem = name.toLower().split(separators, Qt::SkipEmptyParts).join(QLatin1Char('-')).left(32);
    if (stem.endsWith(QLatin1Char('-'))) stem.chop(1);
    if (stem.isEmpty()) stem = QStringLiteral("project");
    return stem + QLatin1Char('-') + suffix;
}

// Give immediate feedback for common mistakes. The store still checks the
// full path, its ancestors and the destination again when creating the file.
QString projectDirectoryIssue(const QString &path) {
    if (path.isEmpty())
        return BlueprintV2ProjectDialog::tr("Use Browse to select or create an empty folder, or enter its full path.");
    QString error;
    if (!WorkspaceFilePolicy::validatePathSpelling(path, &error)) return error;
    const QString local = QDir::fromNativeSeparators(path);
    const auto parts = local.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (!QDir::isAbsolutePath(local) || local.startsWith(QStringLiteral("//")) ||
        local.startsWith(QLatin1Char(':')) ||
#ifdef Q_OS_WIN
        local.mid(1, 2) != QStringLiteral(":/") ||
#endif
        parts.contains(QStringLiteral(".")) || parts.contains(QStringLiteral("..")))
        return BlueprintV2ProjectDialog::tr("Enter the full path of a local folder or use Browse.");
    const QFileInfo info(local);
    if (!info.exists())
        return BlueprintV2ProjectDialog::tr("This folder does not exist. Use Browse to create or select an empty folder.");
    if (!info.isDir() || info.isSymLink() || !info.isReadable())
        return BlueprintV2ProjectDialog::tr("Choose a readable local folder that is not a link.");
    if (!QDir(local).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        return BlueprintV2ProjectDialog::tr("This folder is not empty. Check for hidden files or choose another empty folder.");
    return {};
}

QJsonObject emptyRegistry() {
    return QJsonObject{{QStringLiteral("descriptors"), QJsonArray()}, {QStringLiteral("trustedLocks"), QJsonArray()}};
}

bool readUtf8(const QString &path, qsizetype limit, QString &text) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return false;
    const QByteArray bytes = file.read(limit + 1);
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    text = decoder.decode(bytes);
    return file.error() == QFileDevice::NoError && bytes.size() <= limit && !decoder.hasError();
}

QString failureDetail(const QJsonObject &reply, const QString &error) {
    QString text = error;
    const auto result = reply.value(QStringLiteral("result")).toObject();
    if (result.contains(QStringLiteral("code"))) {
        const auto message = result.value(QStringLiteral("message")).toString();
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += result.value(QStringLiteral("code")).toString();
        if (!message.isEmpty()) text += QStringLiteral(": ") + message;
    }
    for (const auto &value : result.value(QStringLiteral("diagnostics")).toArray()) {
        const auto diagnostic = value.toObject();
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += diagnostic.value(QStringLiteral("path")).toString() + QLatin1Char(' ') +
                diagnostic.value(QStringLiteral("code")).toString() + QStringLiteral(": ") +
                diagnostic.value(QStringLiteral("message")).toString();
    }
    return text.trimmed();
}
}

QString BlueprintV2ProjectDialog::builtInBundlePath() {
    static const bool initialized = [] {
        Q_INIT_RESOURCE(qt_editor_catalog);
        return true;
    }();
    Q_UNUSED(initialized)
    return QStringLiteral(":/qt-editor-catalog/trust.json");
}

BlueprintV2ProjectDialog::BlueprintV2ProjectDialog(QWidget *parent)
    : QDialog(parent), m_reader(new BlueprintV2Reader(this)), m_registry(emptyRegistry()) {
    setObjectName(QStringLiteral("v2ProjectDialog"));
    setWindowTitle(tr("New Blueprint project"));
    auto *form = new QFormLayout(this);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);

    m_projectName = new QLineEdit(this);
    m_projectName->setObjectName(QStringLiteral("v2ProjectNameEdit"));
    form->addRow(tr("Project name"), m_projectName);

    m_projectId = new QLineEdit(this);
    m_projectId->setObjectName(QStringLiteral("v2ProjectIdEdit"));
    m_projectId->setPlaceholderText(tr("Suggested from the project name"));
    form->addRow(tr("Project ID"), m_projectId);

    auto *directoryRow = new QWidget(this);
    auto *directoryLayout = new QHBoxLayout(directoryRow);
    directoryLayout->setContentsMargins(0, 0, 0, 0);
    m_directory = new QLineEdit(directoryRow);
    m_directory->setObjectName(QStringLiteral("v2ProjectDirectoryEdit"));
    m_directory->setPlaceholderText(tr("Choose an existing empty folder"));
    auto *directoryBrowse = new QPushButton(tr("Browse..."), directoryRow);
    directoryBrowse->setObjectName(QStringLiteral("v2ProjectDirectoryBrowseButton"));
    directoryLayout->addWidget(m_directory);
    directoryLayout->addWidget(directoryBrowse);
    form->addRow(tr("Project directory"), directoryRow);
    m_directoryHint = new QLabel(this);
    m_directoryHint->setObjectName(QStringLiteral("v2ProjectDirectoryHint"));
    m_directoryHint->setTextFormat(Qt::PlainText);
    m_directoryHint->setWordWrap(true);
    form->addRow(m_directoryHint);

    m_librarySource = new QComboBox(this);
    m_librarySource->setObjectName(QStringLiteral("v2ProjectLibrarySource"));
    m_librarySource->addItem(tr("Built-in Qt Widgets (bundled with the editor)"), QStringLiteral("builtin"));
    m_librarySource->addItem(tr("External JSON file"), QStringLiteral("external"));
    m_librarySource->addItem(tr("No plugins"), QStringLiteral("none"));
    form->addRow(tr("Node library"), m_librarySource);

    auto *bundleRow = new QWidget(this);
    auto *bundleLayout = new QHBoxLayout(bundleRow);
    bundleLayout->setContentsMargins(0, 0, 0, 0);
    m_bundle = new QLineEdit(bundleRow);
    m_bundle->setObjectName(QStringLiteral("v2TrustedBundleEdit"));
    m_bundle->setPlaceholderText(tr("Choose a trusted JSON file outside the project folder"));
    auto *bundleBrowse = new QPushButton(tr("Browse..."), bundleRow);
    bundleBrowse->setObjectName(QStringLiteral("v2ProjectTrustBundleBrowseButton"));
    bundleLayout->addWidget(m_bundle);
    bundleLayout->addWidget(bundleBrowse);
    form->addRow(tr("Trusted declaration bundle"), bundleRow);

    auto *note = new QLabel(tr("No plugins are installed or executed. Choose the same library when reopening the project."), this);
    note->setWordWrap(true);
    form->addRow(note);

    m_targets = new QComboBox(this);
    m_targets->setObjectName(QStringLiteral("v2ProjectTargetCombo"));
    form->addRow(tr("Target"), m_targets);

    m_nodes = new QListWidget(this);
    m_nodes->setObjectName(QStringLiteral("v2ProjectCatalogNodes"));
    m_nodes->setSelectionMode(QAbstractItemView::NoSelection);
    m_nodes->setMaximumHeight(150);
    form->addRow(tr("Available node types"), m_nodes);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("v2ProjectCatalogStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Catalog"), m_status);

    auto *buttons = new QDialogButtonBox(this);
    m_accept = buttons->addButton(tr("Create"), QDialogButtonBox::AcceptRole);
    m_accept->setObjectName(QStringLiteral("v2ProjectDialogAcceptButton"));
    m_accept->setDefault(true);
    auto *cancel = buttons->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    cancel->setObjectName(QStringLiteral("v2ProjectDialogCancelButton"));
    form->addRow(buttons);

    m_catalogTimer = new QTimer(this);
    m_catalogTimer->setSingleShot(true);
    m_catalogTimer->setInterval(0);
    connect(m_catalogTimer, &QTimer::timeout, this, &BlueprintV2ProjectDialog::refreshCatalog);
    connect(m_reader, &BlueprintV2Reader::finished, this, &BlueprintV2ProjectDialog::handleReaderFinished);
    connect(directoryBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getExistingDirectory(this, tr("Project directory"), directory());
        if (!path.isEmpty() && path != directory()) m_directory->setText(path);
        else updateAcceptState(); // The same directory may now be empty.
    });
    connect(bundleBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Trusted declaration bundle"), {}, QStringLiteral("JSON (*.json)"));
        if (!path.isEmpty()) m_bundle->setText(path);
    });
    connect(m_directory, &QLineEdit::textChanged, this, &BlueprintV2ProjectDialog::updateAcceptState);
    // Keep the suffix stable while typing, including for names with no ASCII letters.
    const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(12);
    connect(m_projectName, &QLineEdit::textChanged, this, [this, suffix](const QString &name) {
        if (m_projectId->text().isEmpty() || m_projectId->text() == m_suggestedId) {
            m_suggestedId = suggestProjectId(name, suffix);
            m_projectId->setText(m_suggestedId);
        }
        updateAcceptState();
    });
    connect(m_projectId, &QLineEdit::textChanged, this, &BlueprintV2ProjectDialog::updateAcceptState);
    connect(m_targets, qOverload<int>(&QComboBox::currentIndexChanged), this, &BlueprintV2ProjectDialog::updateAcceptState);
    const auto updateLibrary = [this, form, bundleRow] {
        const bool external = m_librarySource->currentData().toString() == QStringLiteral("external");
        form->labelForField(bundleRow)->setVisible(external);
        bundleRow->setVisible(external);
        scheduleCatalog();
    };
    connect(m_librarySource, &QComboBox::currentIndexChanged, this, updateLibrary);
    connect(m_bundle, &QLineEdit::textChanged, this, &BlueprintV2ProjectDialog::scheduleCatalog);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] { accept(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    resize(680, 440);
    updateLibrary();
}

QString BlueprintV2ProjectDialog::directory() const { return m_directory->text(); }
QString BlueprintV2ProjectDialog::projectId() const { return m_projectId->text(); }
QString BlueprintV2ProjectDialog::projectName() const { return m_projectName->text(); }
QJsonObject BlueprintV2ProjectDialog::registry() const { return m_registry; }

QString BlueprintV2ProjectDialog::targetId() const {
    if (!m_targets || m_targets->currentIndex() < 0) return {};
    return m_targets->currentData().toString();
}

void BlueprintV2ProjectDialog::setConfiguration(const QString &node, const QString &entry) {
    m_reader->setConfiguration(node, entry);
    scheduleCatalog();
}

bool BlueprintV2ProjectDialog::event(QEvent *event) {
    if (event->type() == QEvent::WindowActivate && m_accept) updateAcceptState();
    return QDialog::event(event);
}

void BlueprintV2ProjectDialog::accept() {
    updateAcceptState();
    if (!m_accept->isEnabled()) return;
    QDialog::accept();
}

void BlueprintV2ProjectDialog::scheduleCatalog() {
    // Invalidate the old selection synchronously, even before the next event loop turn.
    m_reader->cancel();
    m_catalogPending = true;
    m_registry = emptyRegistry();
    m_targets->clear();
    m_nodes->clear();
    updateAcceptState();
    m_catalogTimer->start();
}

bool BlueprintV2ProjectDialog::readBundle(QString *error) {
    const auto source = m_librarySource->currentData().toString();
    QString path;
    if (source == QStringLiteral("builtin")) path = builtInBundlePath();
    else if (source == QStringLiteral("external")) path = m_bundle->text();
    if (path.isEmpty()) {
        m_registry = emptyRegistry();
        return true;
    }
    if (!WorkspaceFilePolicy::validatePathSpelling(path, error)) return false;
    QString text;
    if (!readUtf8(path, 16 * 1024 * 1024, text)) {
        if (error) {
            *error = source == QStringLiteral("external")
                ? tr("Cannot read the external JSON file. Check the full path, including leading and trailing spaces.")
                : tr("Cannot read the trusted declaration bundle.");
        }
        return false;
    }
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(text.toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = tr("Invalid trusted declaration bundle JSON.");
        return false;
    }
    const auto bundle = document.object();
    if (!bundle.contains(QStringLiteral("descriptors")) || !bundle.contains(QStringLiteral("trustedLocks"))) {
        if (error) *error = tr("Invalid trusted declaration bundle: descriptors and trustedLocks are required.");
        return false;
    }
    m_registry = bundle;
    return true;
}

void BlueprintV2ProjectDialog::refreshCatalog() {
    QString error;
    if (!readBundle(&error)) {
        m_reader->cancel();
        m_bundleValid = false;
        m_catalogPending = false;
        m_registry = emptyRegistry();
        m_targets->clear();
        m_nodes->clear();
        m_status->setText(tr("Catalog unavailable: %1").arg(error));
        updateAcceptState();
        return;
    }
    m_bundleValid = true;
    m_catalogPending = true;
    m_targets->clear();
    m_nodes->clear();
    m_status->setText(tr("Loading catalog…"));
    updateAcceptState();
    m_reader->catalog(m_registry);
}

void BlueprintV2ProjectDialog::handleReaderFinished(const QJsonObject &reply, const QString &error) {
    if (error.isEmpty() && reply.value(QStringLiteral("operation")).toString() != QStringLiteral("catalog")) return;
    m_catalogPending = false;
    if (!error.isEmpty()) {
        m_targets->clear();
        m_nodes->clear();
        m_status->setText(tr("Catalog unavailable: %1").arg(error));
        updateAcceptState();
        return;
    }
    const auto result = reply.value(QStringLiteral("result")).toObject();
    if (result.value(QStringLiteral("status")).toString() != QStringLiteral("catalog")) {
        m_targets->clear();
        m_nodes->clear();
        m_status->setText(tr("Catalog unavailable: %1").arg(failureDetail(reply, error)));
        updateAcceptState();
        return;
    }
    const QString previous = m_targets->currentData().toString();
    m_targets->blockSignals(true);
    m_targets->clear();
    const auto targets = result.value(QStringLiteral("targets")).toArray();
    for (const auto &value : targets) {
        const auto target = value.toObject();
        const auto targetId = target.value(QStringLiteral("targetId")).toString();
        m_targets->addItem(targetId, targetId);
        m_targets->setItemData(m_targets->count() - 1, target.value(QStringLiteral("pluginId")).toString(), Qt::ToolTipRole);
    }
    int selected = m_targets->findData(previous);
    if (selected < 0 && m_targets->count() > 0) selected = 0;
    if (selected >= 0) m_targets->setCurrentIndex(selected);
    m_targets->blockSignals(false);

    m_nodes->clear();
    const auto nodes = result.value(QStringLiteral("nodes")).toArray();
    for (const auto &value : nodes) {
        const auto node = value.toObject();
        QStringList supported;
        for (const auto &target : node.value(QStringLiteral("supportedTargets")).toArray()) supported << target.toString();
        auto *item = new QListWidgetItem(QStringLiteral("%1 — %2 (%3) [%4]").arg(
            node.value(QStringLiteral("displayName")).toString(),
            node.value(QStringLiteral("category")).toString(),
            node.value(QStringLiteral("typeId")).toString(),
            node.value(QStringLiteral("pluginId")).toString()), m_nodes);
        item->setToolTip(tr("Supported targets: %1").arg(supported.join(QStringLiteral(", "))));
        item->setData(Qt::UserRole, node.value(QStringLiteral("typeId")).toString());
        item->setData(Qt::UserRole + 1, node.value(QStringLiteral("category")).toString());
        item->setData(Qt::UserRole + 2, node.value(QStringLiteral("pluginId")).toString());
        item->setData(Qt::UserRole + 3, supported);
    }
    if (targets.isEmpty()) {
        m_status->setText(tr("No trusted targets are available. Select the built-in Qt library or a trusted external JSON file."));
    } else {
        m_status->setText(tr("%1 target(s), %2 node type(s) available.").arg(targets.size()).arg(nodes.size()));
    }
    updateAcceptState();
}

void BlueprintV2ProjectDialog::updateAcceptState() {
    m_targets->setEnabled(m_targets->count() > 0 && !m_catalogPending);
    const QString issue = projectDirectoryIssue(directory());
    m_directoryHint->setText(issue);
    m_directoryHint->setVisible(!issue.isEmpty());
    const bool ready = m_bundleValid && !m_catalogPending && issue.isEmpty() &&
        !projectId().trimmed().isEmpty() && !projectName().trimmed().isEmpty() &&
        !targetId().trimmed().isEmpty();
    m_accept->setEnabled(ready);
}
