#include "app/project_paths.h"

#include "app/editor_example.h"
#include "generation/workspace_io.h"
#include "workspace/workspace_file_policy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>

namespace {
QString message(const char *text)
{
    return QCoreApplication::translate("ProjectPaths", text);
}
}

// No project metadata. A copied tree or a replaced directory does not
// acquire another project's output locations or trust settings.
QString ProjectPaths::directoryKey(const QString &blueprint)
{
    if (!WorkspaceIo::checkPath(blueprint, "blueprint.json", nullptr)) return {};
    const QFileInfo info(blueprint);
    const auto root = WorkspaceFilePolicy::entryIdentity(info.absolutePath());
    const auto child = WorkspaceFilePolicy::entryIdentity(blueprint);
    if (root.isEmpty() || child.isEmpty()) return {};
    return "projectLayouts/" + WorkspaceIo::sha256(
        (info.canonicalFilePath() + "/" + root + "/" + child).toUtf8());
}

bool ProjectPaths::conflictsWithBlueprint(const QString &buildDirectory)
{
    if (!QDir::isAbsolutePath(buildDirectory)) return false;
    auto path = QDir::cleanPath(QDir::fromNativeSeparators(buildDirectory));
    const QDir build(path);
    // Both the build root and CMakeFiles receive files on every configure.
    if (QFileInfo::exists(build.filePath("blueprint/blueprint.json"))
        || QFileInfo::exists(build.filePath("CMakeFiles/blueprint.json"))) return true;
    // CMake can create missing subdirectories. Check their existing ancestors
    // for a single-file blueprint, but allow a sibling of the blueprint folder.
    for (;;) {
        if (QFileInfo::exists(QDir(path).filePath("blueprint.json"))) return true;
        const auto parent = QFileInfo(path).absolutePath();
        if (parent == path) return false;
        path = parent;
    }
}

QString ProjectPaths::locate(const QString &directory)
{
    if (!WorkspaceFilePolicy::validatePathSpelling(directory)) return {};
    const QDir dir(directory);
    if (directory.trimmed().isEmpty() || !dir.exists()) return {};
    if (QFileInfo(dir.filePath("blueprint.json")).isFile()) return dir.absolutePath();
    if (QFileInfo(dir.filePath("blueprint/blueprint.json")).isFile()
        && WorkspaceIo::checkPath(dir.absolutePath(), "blueprint/blueprint.json", nullptr))
        return dir.absoluteFilePath("blueprint");
    return {};
}

QString ProjectPaths::check(const QString &parent, const QString &folder)
{
    if (folder.trimmed().isEmpty() || folder.contains('/') || !WorkspaceFilePolicy::safeRelative(folder))
        return message(QT_TRANSLATE_NOOP("ProjectPaths", "Enter a valid single folder name in Advanced settings."));
    const auto local = QDir::fromNativeSeparators(parent);
    const auto parts = local.split('/');
    if (!QDir::isAbsolutePath(local) || local.startsWith("//") || local.startsWith(':')
        || parts.contains(".") || parts.contains("..") || !QFileInfo(local).isWritable())
        return message(QT_TRANSLATE_NOOP("ProjectPaths", "Choose an existing writable parent folder."));
    QString error;
    if (!EditorExample::checkOutputParentDirectory(local, &error)) return error;
    QDir cursor(local);
    do {
        if (QFileInfo(cursor.filePath("blueprint/blueprint.json")).isFile())
            return message(QT_TRANSLATE_NOOP("ProjectPaths", "Choose a parent outside an existing project."));
    } while (cursor.cdUp());
    if (QFileInfo::exists(QDir(local).filePath(folder)))
        return message(QT_TRANSLATE_NOOP("ProjectPaths", "That folder already exists. Choose a different folder name."));
    // WorkspaceIo relative paths are generated ASCII file names. The user
    // supplied folder belongs to the absolute root and may contain Unicode.
    return {};
}

bool ProjectPaths::makeDirectory(const QString &absolute)
{
    const QFileInfo info(absolute);
    if (!WorkspaceFilePolicy::safeRelative(info.fileName())
        || !WorkspaceIo::checkPath(info.absolutePath(), "blueprint.json", nullptr)
        || !info.dir().mkdir(info.fileName())) return false;
    const auto id = WorkspaceFilePolicy::entryIdentity(absolute);
    if (id.isEmpty() || !WorkspaceIo::checkPath(absolute, "blueprint.json", nullptr)) return false;
    m_created.append({absolute, id});
    return true;
}

bool ProjectPaths::create(const QString &parent, const QString &folder, QString *error)
{
    const auto issue = check(parent, folder);
    if (!issue.isEmpty()) return WorkspaceIo::fail(error, issue);
    m_root = QDir(parent).absoluteFilePath(folder);
    if (!makeDirectory(m_root) || !makeDirectory(blueprint()))
        return WorkspaceIo::fail(error, message(QT_TRANSLATE_NOOP("ProjectPaths", "Cannot create the project folder. Check permissions and try again.")));
    return true;
}

bool ProjectPaths::isCurrent() const
{
    // Creating a project can span a modal prompt or an asynchronous save.
    // Both directories must still be the entries reserved by create().
    if (m_root.isEmpty() || m_created.size() != 2 || m_created.first().first != m_root
        || m_created.last().first != blueprint()
        || !WorkspaceIo::checkPath(blueprint(), "blueprint.json", nullptr)) return false;
    for (const auto &entry : m_created)
        if (entry.second != WorkspaceFilePolicy::entryIdentity(entry.first)) return false;
    return true;
}

ProjectPaths::~ProjectPaths()
{
    // A moved child may have been placed under a replacement project root.
    if (!m_root.isEmpty() && !m_created.isEmpty()
        && m_created.first().second != WorkspaceFilePolicy::entryIdentity(m_root)) return;
    while (!m_created.isEmpty()) {
        const auto entry = m_created.takeLast();
        if (WorkspaceIo::checkPath(entry.first, "blueprint.json", nullptr)
            && entry.second == WorkspaceFilePolicy::entryIdentity(entry.first))
            QDir().rmdir(entry.first); // Refuses nonempty directories, including hidden files.
    }
}

void ProjectPaths::commit()
{
    if (!isCurrent()) return;
    const auto key = directoryKey(blueprint());
    if (!key.isEmpty()) QSettings().setValue(key, true);
    release();
}

QString ProjectPaths::managedRoot(const QString &blueprint)
{
    if (QFileInfo(blueprint).fileName() != "blueprint") return {};
    const auto key = directoryKey(blueprint);
    if (key.isEmpty() || !QSettings().value(key).toBool()) return {};
    return QFileInfo(blueprint).absolutePath();
}

bool ProjectPaths::ensureWorkspace(const QString &blueprint, const QString &candidate, QString *error)
{
    if (candidate.isEmpty() || QFileInfo::exists(candidate)) return true;
    const auto root = managedRoot(blueprint);
    if (root.isEmpty() || candidate != QDir(root).filePath("workspace")) return true;
    if (!WorkspaceIo::checkPath(root, "workspace", error)) return false;
    if (!QDir(root).mkdir("workspace"))
        return WorkspaceIo::fail(error, message(QT_TRANSLATE_NOOP("ProjectPaths", "Cannot create the workspace. Check folder permissions.")));
    return true;
}
