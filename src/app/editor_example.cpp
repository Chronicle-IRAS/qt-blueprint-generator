#include "app/editor_example.h"

#include "app/blueprint_v2_project_dialog.h"
#include "blueprint/blueprint_document.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"
#include "workspace/workspace_file_policy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QResource>
#include <QTemporaryDir>

// Q_INIT_RESOURCE needs a global namespace reference when linked from a static library.
static QByteArray legacyResource(const QString &relative)
{
    static const bool initialized = [] {
        Q_INIT_RESOURCE(offline_editor_example);
        return true;
    }();
    Q_UNUSED(initialized)
    QFile file(QStringLiteral(":/editor-example/") + relative);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.readAll();
    return file.error() == QFileDevice::NoError ? bytes : QByteArray{};
}

namespace EditorExample {
namespace {
QByteArray exampleResource(const QString &relative)
{
    if (relative != "trust.json" && relative != "blueprint.json")
        return legacyResource(relative);

    QFile catalog(BlueprintV2ProjectDialog::builtInBundlePath());
    if (!catalog.open(QIODevice::ReadOnly))
        return {};
    const auto bundle = catalog.readAll();
    const auto locks = QJsonDocument::fromJson(bundle).object().value("trustedLocks").toArray();
    if (catalog.error() != QFileDevice::NoError || locks.isEmpty())
        return {};
    if (relative == "trust.json")
        return bundle;

    auto blueprint = QJsonDocument::fromJson(legacyResource(relative)).object();
    if (blueprint.isEmpty())
        return {};
    blueprint.insert("pluginLocks", locks);
    return WorkspaceIo::json(blueprint);
}
const auto entries = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System;
const auto marker = QStringLiteral(".qtblueprint-offline-example.json");

Paths examplePaths(const QDir &root)
{
    return {root.filePath("project"), root.filePath("trust.json"), root.filePath("workspace"),
            root.filePath("build"), root.filePath("export")};
}

// Keep metadata outside the strict single-file project and the initially empty
// workspace. Directory IDs survive edits to the blueprint and candidate files.
bool writeMarker(const QDir &root, const Paths &paths)
{
    const auto project = WorkspaceFilePolicy::entryIdentity(paths.project);
    const auto workspace = WorkspaceFilePolicy::entryIdentity(paths.workspace);
    const auto build = WorkspaceFilePolicy::entryIdentity(paths.build);
    const auto output = WorkspaceFilePolicy::entryIdentity(paths.exportDirectory);
    const auto bytes = WorkspaceIo::json({{"project", project}, {"workspace", workspace},
                                         {"build", build}, {"export", output}});
    QFile file(root.filePath(marker));
    return !project.isEmpty() && !workspace.isEmpty() && !build.isEmpty() && !output.isEmpty()
        && file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        && file.write(bytes) == bytes.size() && file.flush();
}

bool writeResource(const QString &source, const QString &destination)
{
    // QFile::copy from a resource can leave the user's editable copy read-only.
    const auto bytes = exampleResource(source);
    QFile file(destination);
    return !bytes.isEmpty() && file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        && file.write(bytes) == bytes.size() && file.flush();
}

bool unchanged(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return !bytes.isEmpty() && QFileInfo(path).isFile() && file.open(QIODevice::ReadOnly)
        && file.size() == bytes.size() && file.read(bytes.size()) == bytes;
}

bool insideProject(QDir dir)
{
    do {
        const auto names = dir.entryList(entries);
        if (names.contains("blueprint.json", Qt::CaseInsensitive)
            || dir.exists("blueprint/blueprint.json")
            || names.contains("generation-manifest.json", Qt::CaseInsensitive)
            || (dir.exists("src/contracts/blueprint.json") && dir.exists("src/contracts/source-blueprint.json")))
            return true;
    } while (dir.cdUp());
    return false;
}

QJsonObject readMarker(const QDir &root)
{
    const QFileInfo info(root.filePath(marker));
    if (!info.isFile() || info.isSymLink() || info.size() > 1024)
        return {};
    QFile file(info.filePath());
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.read(1025)).object();
}

bool hasOfflineBatches(const QString &workspace)
{
    if (!QFileInfo(QDir(workspace).filePath("generation-manifest.json")).isFile())
        return false;
    // manifest() bounds the input and validates the complete workspace schema.
    const auto batches = WorkspaceFilePolicy::manifest(workspace).value("batches").toObject();
    for (const auto &id : {QStringLiteral("compute"), QStringLiteral("result")}) {
        const auto batch = batches.value(QStringLiteral("example_") + id).toObject();
        if (batch.value("nodeId") != id || batch.value("model") != "offline-example")
            return false;
    }
    return true;
}
} // namespace

bool isOfflineDirectory(const QString &directory)
{
    if (directory.isEmpty())
        return false;
    const auto canonical = QFileInfo(directory).canonicalFilePath();
    if (canonical.isEmpty())
        return false;
    const QFileInfo dir(canonical);
    const auto record = readMarker(dir.absoluteDir());
    if (!record.isEmpty()) {
        const auto id = WorkspaceFilePolicy::entryIdentity(canonical);
        if (!id.isEmpty() && (record.value("project").toString() == id
                              || record.value("workspace").toString() == id))
            return true;
    }
    return hasOfflineBatches(canonical);
}

std::optional<Paths> pairedPaths(const QString &project)
{
    const auto canonical = QFileInfo(project).canonicalFilePath();
    if (canonical.isEmpty())
        return {};
    const auto root = QFileInfo(canonical).absoluteDir();
    auto paths = examplePaths(root);
    if (QDir(canonical) != QDir(paths.project)
        || !WorkspaceIo::checkPath(paths.workspace, "generation-manifest.json", nullptr))
        return {};
    const auto record = readMarker(root);
    const auto projectId = record.value("project").toString();
    const auto workspaceId = record.value("workspace").toString();
    if (!projectId.isEmpty() && !workspaceId.isEmpty()
        && WorkspaceFilePolicy::entryIdentity(canonical) == projectId
        && WorkspaceFilePolicy::entryIdentity(paths.workspace) == workspaceId) {
        // Identity alone follows links. Require the original directory at its
        // expected path, and never interpret marker content as a filesystem path.
        const auto keepOriginal = [&](QString &path) {
            const QFileInfo dir(path);
            const auto expected = record.value(dir.fileName()).toString();
            if (expected.isEmpty() || !WorkspaceIo::checkPath(root.path(), dir.fileName(), nullptr)
                || !dir.isDir() || WorkspaceFilePolicy::entryIdentity(path) != expected)
                path.clear();
        };
        keepOriginal(paths.build);
        keepOriginal(paths.exportDirectory);
        // Export only accepts empty destinations. An untouched directory ID
        // does not mean its contents are still safe to use.
        if (!paths.exportDirectory.isEmpty()) {
            const QDir output(paths.exportDirectory);
            if (!output.isReadable() || !output.isEmpty(entries)) paths.exportDirectory.clear();
        }
        return paths;
    }

    // Older examples and copied pairs have no matching directory IDs. A
    // matching blueprint alone is also a perfectly ordinary editable fixture.
    if (WorkspaceIo::checkPath(root.path(), "trust.json", nullptr)
        && (unchanged(paths.bundle, exampleResource("trust.json"))
            || unchanged(paths.bundle, legacyResource("trust.json")))
        && hasOfflineBatches(paths.workspace)) {
        paths.build.clear();
        paths.exportDirectory.clear();
        return paths;
    }
    return {};
}

QString pairedWorkspace(const QString &project)
{
    const auto paths = pairedPaths(project);
    return paths ? paths->workspace : QString();
}

QString sourceDigest()
{
    const auto bytes = exampleResource("blueprint.json");
    return bytes.isEmpty() ? QString() : WorkspaceIo::sha256(bytes);
}

bool matchesSourceDigest(const QString &digest)
{
    return !digest.isEmpty() && (digest == sourceDigest()
        || digest == WorkspaceIo::sha256(legacyResource("blueprint.json")));
}

bool checkParentDirectory(const QString &parent, QString *error)
{
    if (error)
        error->clear();
    if (!WorkspaceFilePolicy::validatePathSpelling(parent, error)
        || !WorkspaceIo::checkPath(parent, "blueprint.json", error))
        return false;
    if (insideProject(QDir(parent)))
        return WorkspaceIo::fail(error, QCoreApplication::translate("EditorExample", "Choose a folder outside existing projects and workspaces."));
    return true;
}

bool checkOutputParentDirectory(const QString &parentDirectory, QString *error,
                                const QStringList &configuredOutputs)
{
    if (!checkParentDirectory(parentDirectory, error))
        return false;

    // Custom paths may be empty of generated files and need not share a parent.
    // Use directory identities as well as paths to catch aliases and junctions.
    QStringList paths, identities;
    for (const auto &output : configuredOutputs) {
        const auto path = QDir::fromNativeSeparators(output);
        if (!QDir::isAbsolutePath(path)) continue;
        paths.append(QDir::cleanPath(path));
        const auto id = WorkspaceFilePolicy::entryIdentity(paths.last());
        if (!id.isEmpty()) identities.append(id);
    }
#ifdef Q_OS_WIN
    constexpr auto pathCase = Qt::CaseInsensitive;
#else
    constexpr auto pathCase = Qt::CaseSensitive;
#endif

    // A fresh output folder has no manifest yet. Check only the selected
    // directory and its ancestors so existing siblings never block creation.
    QDir dir(QDir::cleanPath(parentDirectory));
    do {
        const bool namedOutput = dir.dirName().startsWith("QtBlueprint-output-", Qt::CaseInsensitive);
        const bool outputLayout = QFileInfo(dir.filePath("workspace")).isDir()
            && QFileInfo(dir.filePath("build")).isDir()
            && QFileInfo(dir.filePath("export")).isDir();
        const bool cmakeBuild = QFileInfo(dir.filePath("CMakeCache.txt")).isFile()
            && QFileInfo(dir.filePath("CMakeFiles")).isDir();
        if (namedOutput || outputLayout || cmakeBuild || paths.contains(dir.absolutePath(), pathCase)
            || (!identities.isEmpty() && identities.contains(WorkspaceFilePolicy::entryIdentity(dir.absolutePath()))))
            return WorkspaceIo::fail(error, QCoreApplication::translate(
                "EditorExample", "Choose a folder outside existing output folders."));
    } while (dir.cdUp());
    return true;
}

std::optional<Paths> create(const QString &parent, QString *error)
{
    if (!checkOutputParentDirectory(parent, error)) return std::nullopt;
    // Exclusive creation, automatic cleanup on failure, persistent on success.
    QTemporaryDir folder(QDir(parent).filePath("QtBlueprint-XXXXXX"));
    if (!folder.isValid()) {
        WorkspaceIo::fail(error, folder.errorString());
        return std::nullopt;
    }
    const QDir root(folder.path());
    const Paths paths = examplePaths(root);
    if (!root.mkdir("project") || !root.mkdir("workspace") || !root.mkdir("build") || !root.mkdir("export")
        || !writeResource("blueprint.json", root.filePath("project/blueprint.json"))
        || !writeResource("trust.json", paths.bundle) || !writeMarker(root, paths)) {
        WorkspaceIo::fail(error, QCoreApplication::translate("EditorExample", "Could not create the offline example. Choose a writable folder."));
        return std::nullopt;
    }
    folder.setAutoRemove(false);
    return paths;
}

bool prepareReviews(const Paths &paths, const BlueprintDocument &document,
                    const QString &sourceIdentity, QString *error)
{
    if (error)
        error->clear();
    const QDir root(QFileInfo(paths.project).absolutePath());
    const auto expected = examplePaths(root);
    if (paths.project != expected.project || paths.workspace != expected.workspace || paths.bundle != expected.bundle
        || pairedWorkspace(paths.project) != paths.workspace
        || !WorkspaceIo::checkPath(root.path(), "project/blueprint.json", error)
        || !WorkspaceIo::checkPath(root.path(), "trust.json", error)
        || !WorkspaceIo::checkPath(paths.workspace, "generation-manifest.json", error)
        || !QDir(paths.workspace).isReadable() || !QDir(paths.workspace).isEmpty(entries)
        || QDir(paths.project).entryList(entries) != QStringList{"blueprint.json"}
        || !unchanged(root.filePath("project/blueprint.json"), exampleResource("blueprint.json"))
        || !unchanged(paths.bundle, exampleResource("trust.json")) || sourceIdentity.isEmpty()
        || document.projectId != "p2b-qt-generation" || document.projectName != "P2B Qt Runtime") {
        return WorkspaceIo::fail(error, QCoreApplication::translate("EditorExample", "The offline example or its workspace changed. Create a fresh example."));
    }

    QVector<GenerationResult> candidates;
    for (const auto &id : {QStringLiteral("compute"), QStringLiteral("result")}) {
        const auto bytes = exampleResource(QStringLiteral("candidates/%1.cpp").arg(id));
        if (bytes.isEmpty())
            return WorkspaceIo::fail(error, QCoreApplication::translate("EditorExample", "Offline example code is unavailable."));
        const auto relative = QStringLiteral("src/modules/%1/implementation/%1.cpp").arg(id);
        const auto summary = QCoreApplication::translate("EditorExample", "Offline example for %1").arg(id);
        candidates.append(GenerationResult{id, summary, {GeneratedFile{relative, {}, QString::fromUtf8(bytes)}}});
    }
    if (!ProjectScaffolder::createRuntime(document, paths.workspace, error))
        return false;
    for (const auto &candidate : candidates) {
        const auto generationId = QStringLiteral("example_") + candidate.nodeId;
        if (!GenerationService::persistCandidate(paths.workspace, generationId, candidate, "offline-example", {}, error)
            || !ReviewStore::openInitial(paths.workspace, generationId, candidate, sourceIdentity, error))
            return false;
    }
    return true;
}

} // namespace EditorExample
