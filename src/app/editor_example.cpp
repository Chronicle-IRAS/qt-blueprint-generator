#include "app/editor_example.h"

#include "blueprint/blueprint_document.h"
#include "generation/generation_service.h"
#include "generation/project_scaffolder.h"
#include "generation/review_store.h"
#include "generation/workspace_io.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QResource>
#include <QTemporaryDir>

// Q_INIT_RESOURCE needs a global namespace reference when linked from a static library.
static QByteArray exampleResource(const QString &relative)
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
const auto entries = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System;

Paths examplePaths(const QDir &root)
{
    return {root.filePath("project"), root.filePath("trust.json"), root.filePath("workspace"),
            root.filePath("build"), root.filePath("export")};
}

bool writeResource(const QString &source, const QString &destination)
{
    // QFile::copy from a resource can leave the user's editable copy read-only.
    const auto bytes = exampleResource(source);
    QFile file(destination);
    return !bytes.isEmpty() && file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        && file.write(bytes) == bytes.size() && file.flush();
}

bool unchanged(const QString &path, const QString &resource)
{
    const auto bytes = exampleResource(resource);
    QFile file(path);
    return !bytes.isEmpty() && QFileInfo(path).isFile() && file.open(QIODevice::ReadOnly)
        && file.size() == bytes.size() && file.read(bytes.size()) == bytes;
}

bool insideProject(QDir dir)
{
    do {
        const auto names = dir.entryList(entries);
        if (names.contains("blueprint.json", Qt::CaseInsensitive)
            || names.contains("generation-manifest.json", Qt::CaseInsensitive)
            || (dir.exists("src/contracts/blueprint.json") && dir.exists("src/contracts/source-blueprint.json")))
            return true;
    } while (dir.cdUp());
    return false;
}
} // namespace

QString sourceDigest()
{
    const auto bytes = exampleResource("blueprint.json");
    return bytes.isEmpty() ? QString() : WorkspaceIo::sha256(bytes);
}

std::optional<Paths> create(const QString &parent, QString *error)
{
    if (error)
        error->clear();
    if (!WorkspaceIo::checkPath(parent, "blueprint.json", error))
        return std::nullopt;
    if (insideProject(QDir(parent))) {
        WorkspaceIo::fail(error, QCoreApplication::translate("EditorExample", "Choose a folder outside existing projects and workspaces."));
        return std::nullopt;
    }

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
        || !writeResource("trust.json", paths.bundle)) {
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
        || !WorkspaceIo::checkPath(root.path(), "project/blueprint.json", error)
        || !WorkspaceIo::checkPath(root.path(), "trust.json", error)
        || !WorkspaceIo::checkPath(paths.workspace, "generation-manifest.json", error)
        || !QDir(paths.workspace).isReadable() || !QDir(paths.workspace).isEmpty(entries)
        || QDir(paths.project).entryList(entries) != QStringList{"blueprint.json"}
        || !unchanged(root.filePath("project/blueprint.json"), "blueprint.json")
        || !unchanged(paths.bundle, "trust.json") || sourceIdentity.isEmpty()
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
