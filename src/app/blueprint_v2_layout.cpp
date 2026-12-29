#include "app/blueprint_v2_layout.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr int SchemaVersion = 1;
constexpr double MinimumZoom = 1e-3;
constexpr double MaximumZoom = 1e3;
constexpr double MaximumCoordinate = 1.0e7;
constexpr qint64 MaximumLayoutBytes = 8 * 1024 * 1024;
constexpr qsizetype MaximumPositions = 1'000'000;
constexpr qsizetype MaximumIdLength = 4096;

bool fail(QString &error, const QString &message)
{
    error = message;
    return false;
}

#ifdef Q_OS_WIN
// QFileInfo::canonicalFilePath() resolves symlinks but not Windows junctions.
// GetFinalPathNameByHandleW follows both and returns the real on-disk path.
QString windowsFinalPath(const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
    HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()),
                                FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return QString();
    QString result;
    const DWORD required = GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (required != 0) {
        std::vector<wchar_t> buffer(static_cast<size_t>(required));
        const DWORD written = GetFinalPathNameByHandleW(handle, buffer.data(), required,
                                                        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (written != 0 && written < required)
            result = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(written));
    }
    CloseHandle(handle);
    if (result.startsWith(QStringLiteral("\\\\?\\")))
        result = result.mid(4);
    result.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return result;
}
#endif

// Resolves the real on-disk identity of `path` so symlinks, junctions and case
// aliases collapse to one canonical pathname. Non-existent leaves are resolved
// through their deepest existing ancestor.
QString resolveCanonicalPath(const QString &path)
{
    QString existing = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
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
            return suffix.isEmpty() ? canonical : QDir(canonical).filePath(suffix);
        }
        const QString name = info.fileName();
        const QString parent = info.absolutePath();
        if (name.isEmpty() || parent == existing)
            return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
        suffix = suffix.isEmpty() ? name : QDir(name).filePath(suffix);
        existing = parent;
    }
}

QString canonicalKey(const QString &blueprintFile)
{
    QString key = resolveCanonicalPath(blueprintFile);
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    return key;
}

bool isLink(const QString &path)
{
#ifdef Q_OS_WIN
    // FindFirstFileW reports the reparse point's own attributes without following
    // it, so symlinks and junctions are detected even when their target is
    // missing (dangling links).
    const QString native = QDir::toNativeSeparators(path);
    WIN32_FIND_DATAW data;
    HANDLE handle = FindFirstFileW(reinterpret_cast<LPCWSTR>(native.utf16()), &data);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    FindClose(handle);
    return (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    return QFileInfo(path).isSymLink();
#endif
}

bool pathIsInside(const QString &path, const QString &directory)
{
    QString p = QDir::cleanPath(path);
    QString d = QDir::cleanPath(directory);
#ifdef Q_OS_WIN
    p = p.toCaseFolded();
    d = d.toCaseFolded();
#endif
    if (p == d)
        return true;
    if (d.endsWith(QLatin1Char('/')) || d.endsWith(QLatin1Char('\\')))
        d.chop(1);
    if (d.isEmpty())
        return true; // `directory` was the filesystem root.
    return p.startsWith(d + QLatin1Char('/')) || p.startsWith(d + QLatin1Char('\\'));
}

// Rejects storage targets that would let a layout write land outside the
// app-private layout directory: the blueprint must not live inside the storage
// directory, the storage directory must not live inside the blueprint project
// directory, and the storage path itself must be link-free.
bool protectPaths(const QString &base, const QString &canonicalSource, const QString &layoutDir,
                  const QString &layoutPath, QString &error)
{
    const QString canonicalLayoutDir = resolveCanonicalPath(layoutDir);
    const QString sourceDir = QFileInfo(canonicalSource).absolutePath();

    if (pathIsInside(canonicalSource, canonicalLayoutDir))
        return fail(error, QStringLiteral("Blueprint path resolves inside the layout storage directory: %1")
                               .arg(canonicalSource));
    if (pathIsInside(canonicalLayoutDir, sourceDir))
        return fail(error, QStringLiteral("Layout storage directory resolves inside the blueprint project directory: %1")
                               .arg(canonicalLayoutDir));

    // Every existing component of the storage path, up to and including the
    // app-local data base, must be a link-free directory.
    QString cursor = QDir::cleanPath(layoutDir);
    const QString root = QDir::cleanPath(base);
    for (;;) {
        if (isLink(cursor))
            return fail(error, QStringLiteral("Blueprint v2 layout storage path contains a link or reparse point: %1")
                                   .arg(cursor));
        const QFileInfo info(cursor);
        if (info.exists() && !info.isDir())
            return fail(error, QStringLiteral("Blueprint v2 layout storage path is not a directory: %1")
                                   .arg(cursor));
        if (cursor == root)
            break;
        const QString parent = info.absolutePath();
        if (parent == cursor)
            break;
        cursor = QDir::cleanPath(parent);
    }

    if (isLink(layoutPath))
        return fail(error, QStringLiteral("Blueprint v2 layout target is a link or reparse point: %1")
                               .arg(layoutPath));
    const QFileInfo target(layoutPath);
    if (target.exists() && !target.isFile())
        return fail(error, QStringLiteral("Blueprint v2 layout target is not a regular file: %1")
                               .arg(layoutPath));
    return true;
}

bool validId(const QString &id)
{
    // IDs are opaque JSON strings and are never used as path components, so any
    // exact non-empty ID is preserved as-is.
    return !id.isEmpty() && id.size() <= MaximumIdLength;
}

bool validCoordinate(double value)
{
    return std::isfinite(value) && std::fabs(value) <= MaximumCoordinate;
}

bool validateLayout(const BlueprintV2Layout &layout, QString &error)
{
    if (!std::isfinite(layout.zoom) || layout.zoom < MinimumZoom || layout.zoom > MaximumZoom)
        return fail(error, QStringLiteral("Blueprint v2 layout zoom must be finite and within [%1, %2]")
                               .arg(MinimumZoom).arg(MaximumZoom));
    if (!validCoordinate(layout.center.x()) || !validCoordinate(layout.center.y()))
        return fail(error, QStringLiteral("Blueprint v2 layout center must use finite coordinates within +/-%1")
                               .arg(MaximumCoordinate));
    if (layout.positions.size() > MaximumPositions)
        return fail(error, QStringLiteral("Blueprint v2 layout has too many positions"));
    for (auto entry = layout.positions.cbegin(); entry != layout.positions.cend(); ++entry) {
        if (!validId(entry.key()))
            return fail(error, QStringLiteral("Blueprint v2 layout node ID is invalid: %1").arg(entry.key()));
        if (!validCoordinate(entry->x()) || !validCoordinate(entry->y()))
            return fail(error, QStringLiteral("Blueprint v2 layout position for %1 must use finite coordinates within +/-%2")
                                   .arg(entry.key()).arg(MaximumCoordinate));
    }
    return true;
}

QByteArray serialize(const BlueprintV2Layout &layout)
{
    QJsonArray positions;
    QStringList ids = layout.positions.keys();
    // Document order is independent of QHash iteration order.
    std::sort(ids.begin(), ids.end());
    for (const QString &id : ids) {
        const QPointF point = layout.positions.value(id);
        positions.append(QJsonObject{{"id", id}, {"x", point.x()}, {"y", point.y()}});
    }
    const QJsonObject root{
        {"schemaVersion", SchemaVersion},
        {"center", QJsonObject{{"x", layout.center.x()}, {"y", layout.center.y()}}},
        {"zoom", layout.zoom},
        {"positions", positions},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool parse(const QByteArray &bytes, BlueprintV2Layout &layout, QString &error)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return fail(error, QStringLiteral("Blueprint v2 layout file must contain a valid JSON object"));
    const QJsonObject root = document.object();

    const QJsonValue version = root.value("schemaVersion");
    if (!version.isDouble() || version.toDouble() != double(SchemaVersion))
        return fail(error, QStringLiteral("Blueprint v2 layout file has an unsupported schemaVersion"));
    if (!root.value("center").isObject())
        return fail(error, QStringLiteral("Blueprint v2 layout center must be an object"));
    const QJsonObject center = root.value("center").toObject();
    if (!center.value("x").isDouble() || !center.value("y").isDouble())
        return fail(error, QStringLiteral("Blueprint v2 layout center requires numeric x/y"));
    if (!root.value("zoom").isDouble())
        return fail(error, QStringLiteral("Blueprint v2 layout zoom must be numeric"));
    if (!root.value("positions").isArray())
        return fail(error, QStringLiteral("Blueprint v2 layout positions must be an array"));

    BlueprintV2Layout result;
    result.center = QPointF(center.value("x").toDouble(), center.value("y").toDouble());
    result.zoom = root.value("zoom").toDouble();

    const QJsonArray positions = root.value("positions").toArray();
    if (positions.size() > MaximumPositions)
        return fail(error, QStringLiteral("Blueprint v2 layout has too many positions"));

    QHash<QString, QPointF> parsed;
    QSet<QString> ambiguous;
    for (const QJsonValue &value : positions) {
        if (!value.isObject())
            return fail(error, QStringLiteral("Each blueprint v2 layout position must be an object"));
        const QJsonObject position = value.toObject();
        if (!position.value("id").isString() || !position.value("x").isDouble()
            || !position.value("y").isDouble())
            return fail(error, QStringLiteral("Blueprint v2 layout position requires a string id and numeric x/y"));
        const QString id = position.value("id").toString();
        if (!validId(id))
            return fail(error, QStringLiteral("Blueprint v2 layout node ID is invalid: %1").arg(id));
        if (ambiguous.contains(id))
            continue;
        if (parsed.contains(id)) {
            // Ambiguous IDs are never persisted; omit every occurrence.
            ambiguous.insert(id);
            parsed.remove(id);
            continue;
        }
        parsed.insert(id, QPointF(position.value("x").toDouble(), position.value("y").toDouble()));
    }
    result.positions = parsed;
    if (!validateLayout(result, error))
        return false;
    layout = result;
    return true;
}

bool readLayoutBytes(const QString &path, bool &exists, QByteArray &bytes, QString &error)
{
    exists = false;
    bytes.clear();
    const QFileInfo info(path);
    if (!info.exists())
        return true;
    if (!info.isFile())
        return fail(error, QStringLiteral("Blueprint v2 layout path is not a regular file: %1").arg(path));
    if (info.size() > MaximumLayoutBytes)
        return fail(error, QStringLiteral("Blueprint v2 layout file exceeds the size limit: %1").arg(path));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(error, QStringLiteral("Cannot read blueprint v2 layout file %1: %2").arg(path, file.errorString()));
    bytes = file.read(MaximumLayoutBytes + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > MaximumLayoutBytes || !file.atEnd())
        return fail(error, QStringLiteral("Cannot read the complete blueprint v2 layout file within the size limit: %1").arg(path));
    exists = true;
    return true;
}

} // namespace

QString BlueprintV2LayoutStore::pathForBlueprint(const QString &blueprintFile)
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const QByteArray digest = QCryptographicHash::hash(canonicalKey(blueprintFile).toUtf8(),
                                                       QCryptographicHash::Sha256);
    return QDir(base).filePath(QStringLiteral("blueprint-v2-layouts/")
                               + QString::fromLatin1(digest.toHex())
                               + QStringLiteral(".json"));
}

bool BlueprintV2LayoutStore::open(const QString &blueprintFile, BlueprintV2Layout &layout, bool &found, QString &error)
{
    error.clear();
    found = false;
    layout = BlueprintV2Layout{};
    m_opened = false;
    m_baselineExists = false;
    m_baseline.clear();
    m_retainedPositions.clear();
    m_layoutPath.clear();
    m_layoutDir.clear();
    m_canonicalBlueprint.clear();

    if (blueprintFile.trimmed().isEmpty())
        return fail(error, QStringLiteral("Blueprint v2 layout requires a non-empty blueprint pathname"));
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty())
        return fail(error, QStringLiteral("Blueprint v2 layout storage location is unavailable"));

    m_canonicalBlueprint = resolveCanonicalPath(blueprintFile);
    m_layoutDir = QDir(base).filePath(QStringLiteral("blueprint-v2-layouts"));
    m_layoutPath = pathForBlueprint(blueprintFile);

    if (!protectPaths(base, m_canonicalBlueprint, m_layoutDir, m_layoutPath, error))
        return false; // Fail closed; saving stays disabled until a later open().

    bool exists = false;
    QByteArray bytes;
    if (!readLayoutBytes(m_layoutPath, exists, bytes, error))
        return false;

    if (!exists) {
        m_opened = true; // Baseline is "missing"; found == false.
        return true;
    }

    BlueprintV2Layout parsed;
    if (!parse(bytes, parsed, error))
        return false; // Invalid/corrupt: fail closed, saving disabled.

    layout = parsed;
    m_baseline = bytes;
    m_baselineExists = true;
    m_opened = true;
    found = true;
    return true;
}

bool BlueprintV2LayoutStore::restoredPositionChanged(const BlueprintV2Layout &visible) const
{
    BlueprintV2Layout saved;
    QString error;
    if (!parse(m_baseline, saved, error))
        return true;
    for (const auto &id : m_retainedPositions) {
        const auto it = visible.positions.constFind(id);
        if (it != visible.positions.cend()
            && (!saved.positions.contains(id) || it.value() != saved.positions.value(id)))
            return true;
    }
    return false;
}

bool BlueprintV2LayoutStore::commitDeletions(const QSet<QString> &deleted, QString &error)
{
    // A failed save may have been followed by an undo. Prune only IDs still
    // deleted, using the saved snapshot (not newer moves in the live view).
    m_retainedPositions.intersect(deleted);
    if (m_retainedPositions.isEmpty())
        return true;
    BlueprintV2Layout persisted;
    if (!parse(m_baseline, persisted, error))
        return false;
    const auto before = persisted.positions.size();
    for (const auto &id : std::as_const(m_retainedPositions))
        persisted.positions.remove(id);
    if (persisted.positions.size() == before) {
        m_retainedPositions.clear();
        return true;
    }
    return save(persisted, error);
}

bool BlueprintV2LayoutStore::save(BlueprintV2Layout layout, QString &error,
                                  const QSet<QString> &pendingDeletions,
                                  const QSet<QString> &movedBeforeDeletion)
{
    error.clear();
    if (!m_opened)
        return fail(error, QStringLiteral("Blueprint v2 layout saving is disabled; reopen the blueprint layout first"));
    // A moved node with no prior position needs an undo reminder in memory,
    // but must not gain an invented coordinate in the layout file.
    QSet<QString> retained = movedBeforeDeletion & pendingDeletions;
    if (m_baselineExists && !pendingDeletions.isEmpty()) {
        BlueprintV2Layout previous;
        if (!parse(m_baseline, previous, error))
            return false;
        for (const auto &id : pendingDeletions) {
            if (!layout.positions.contains(id) && previous.positions.contains(id)) {
                layout.positions.insert(id, previous.positions.value(id));
                retained.insert(id);
            }
        }
    }
    if (!validateLayout(layout, error))
        return false; // The identity/baseline is intact; the caller may retry with a valid layout.
    if (m_layoutPath.isEmpty())
        return fail(error, QStringLiteral("Blueprint v2 layout storage path is unavailable"));

    // Path protection is checked before creating directories or taking the lock,
    // so an aliased/junctioned storage path can never redirect the write.
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (!protectPaths(base, m_canonicalBlueprint, m_layoutDir, m_layoutPath, error)) {
        m_opened = false;
        return false;
    }

    const QDir directory = QFileInfo(m_layoutPath).absoluteDir();
    if (!directory.exists() && !QDir().mkpath(directory.absolutePath())) {
        m_opened = false;
        return fail(error, QStringLiteral("Cannot create blueprint v2 layout storage directory: %1").arg(directory.absolutePath()));
    }

    QLockFile lock(m_layoutPath + QStringLiteral(".lock"));
    if (!lock.tryLock(0)) {
        m_opened = false;
        return fail(error, QStringLiteral("Another writer holds the blueprint v2 layout lock; reopen before saving again"));
    }

    // Compare-and-swap against the open() baseline: external create/edit/delete.
    bool exists = false;
    QByteArray current;
    if (!readLayoutBytes(m_layoutPath, exists, current, error)) {
        lock.unlock();
        m_opened = false;
        return false;
    }
    if (exists != m_baselineExists || (exists && current != m_baseline)) {
        lock.unlock();
        m_opened = false;
        return fail(error, QStringLiteral("Blueprint v2 layout changed on disk since it was opened; reopen before saving"));
    }

    const QByteArray bytes = serialize(layout);
    if (bytes.size() > MaximumLayoutBytes) {
        lock.unlock();
        m_opened = false;
        return fail(error, QStringLiteral("Blueprint v2 layout exceeds the file size limit"));
    }

    QSaveFile file(m_layoutPath);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        const QString failure = file.errorString();
        lock.unlock();
        m_opened = false;
        return fail(error, QStringLiteral("Cannot commit blueprint v2 layout %1: %2").arg(m_layoutPath, failure));
    }

    lock.unlock();
    m_baseline = bytes;
    m_baselineExists = true;
    m_retainedPositions = std::move(retained);
    return true;
}
