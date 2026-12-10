#include <QtTest/QtTest>

#include "app/blueprint_v2_layout.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

QByteArray read(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void write(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

QString layoutsRoot()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir(base).filePath(QStringLiteral("blueprint-v2-layouts"));
}

#ifdef Q_OS_WIN
// Mirrors windowsFinalPath() in blueprint_v2_layout.cpp exactly.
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

#ifdef Q_OS_WIN
// Independent reimplementation of the OS-level canonicalization, kept so the
// junction test can verify the underlying path resolution without depending on
// BlueprintV2LayoutStore::pathForBlueprint().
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
#endif

void writeLayoutFile(const QString &blueprintFile, const QByteArray &bytes)
{
    const QString path = BlueprintV2LayoutStore::pathForBlueprint(blueprintFile);
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    write(path, bytes);
}

#ifdef Q_OS_WIN
struct WindowsEntry
{
    bool present = false;
    bool reparse = false;
    bool directory = false;
};

WindowsEntry inspectWindowsEntry(const QString &path)
{
    WindowsEntry entry;
    const QString native = QDir::toNativeSeparators(path);
    WIN32_FIND_DATAW data;
    HANDLE handle = FindFirstFileW(reinterpret_cast<LPCWSTR>(native.utf16()), &data);
    if (handle == INVALID_HANDLE_VALUE)
        return entry;
    FindClose(handle);
    entry.present = true;
    entry.reparse = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    entry.directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return entry;
}
#endif

// Recursive removal that never follows symlinks/junctions (including dangling
// ones), so a leftover aliased storage directory is removed without touching
// its target.
bool removePathSafely(const QString &path)
{
#ifdef Q_OS_WIN
    const WindowsEntry entry = inspectWindowsEntry(path);
    if (!entry.present)
        return true;
    if (entry.reparse) {
        const QString native = QDir::toNativeSeparators(path);
        if (entry.directory)
            return RemoveDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16())) != 0;
        return QFile::remove(path);
    }
    if (entry.directory) {
        const QDir dir(path);
        const QFileInfoList children = dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QFileInfo &child : children) {
            if (!removePathSafely(child.absoluteFilePath()))
                return false;
        }
        const QString native = QDir::toNativeSeparators(path);
        return RemoveDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16())) != 0;
    }
    return QFile::remove(path);
#else
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink())
        return true;
    if (info.isSymLink())
        return QFile::remove(path);
    if (info.isDir()) {
        const QDir dir(path);
        const QFileInfoList children = dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QFileInfo &child : children) {
            if (!removePathSafely(child.absoluteFilePath()))
                return false;
        }
        return QDir().rmdir(path);
    }
    return QFile::remove(path);
#endif
}

QJsonObject ctr(double x, double y)
{
    return QJsonObject{{"x", x}, {"y", y}};
}

QJsonObject pos(const QString &id, double x, double y)
{
    return QJsonObject{{"id", id}, {"x", x}, {"y", y}};
}

QByteArray doc(int schemaVersion, const QJsonValue &center, const QJsonValue &zoom, const QJsonValue &positions)
{
    return QJsonDocument(QJsonObject{{"schemaVersion", schemaVersion},
                                     {"center", center},
                                     {"zoom", zoom},
                                     {"positions", positions}})
        .toJson(QJsonDocument::Compact);
}

BlueprintV2Layout sampleLayout()
{
    BlueprintV2Layout layout;
    layout.positions = {
        {"node-1", {12.5, -75.25}},
        {"node-2", {0.0, 0.0}},
        {"node-3", {1.0 / 3.0, 0.1}},
    };
    layout.center = {320.5, -240.25};
    layout.zoom = 1.5;
    return layout;
}

} // namespace

class BlueprintV2LayoutStoreTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void init();
    void cleanupTestCase();

    void missingLayoutUsesIdentityBaselineAndRoundTrips();
    void numericCoordinatesRoundTripExactly();
    void whitespaceAndControlIdsRoundTrip();
    void serializationIsDeterministicAndSorted();
    void corruptLayoutsFailClosedAndDisableSaving_data();
    void corruptLayoutsFailClosedAndDisableSaving();
    void ambiguousNodeIdsAreOmitted();
    void externalCreateEditDeleteConflictRequiresReopen();
    void saveIsDisabledUntilSuccessfulOpen();
    void cooperatingWriterLockBlocksSaveAndDoesNotOverwrite();
    void layoutLivesInAppLocalDataAndNeverWritesSemanticBytes();
    void unusualAndEquivalentBlueprintPathsMapStably();
    void symlinkAliasesShareOneLayout();
    void storagePathProtectionRejectsJunctionAndInsideStorage();
    void layoutStorageInsideBlueprintProjectDirectoryIsRejected();
    void danglingJunctionInStoragePathIsRejected();
};

void BlueprintV2LayoutStoreTest::initTestCase()
{
    QCoreApplication::setOrganizationName(QStringLiteral("BlueprintV2LayoutTests"));
    QCoreApplication::setApplicationName(QStringLiteral("BlueprintV2LayoutTests"));
    removePathSafely(layoutsRoot());
}

void BlueprintV2LayoutStoreTest::init()
{
    removePathSafely(layoutsRoot());
}

void BlueprintV2LayoutStoreTest::cleanupTestCase()
{
    removePathSafely(layoutsRoot());
}

void BlueprintV2LayoutStoreTest::missingLayoutUsesIdentityBaselineAndRoundTrips()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString blueprint = temp.filePath(QStringLiteral("project/blueprint.json"));

    BlueprintV2LayoutStore store;
    BlueprintV2Layout layout = sampleLayout(); // Must be reset by open().
    bool found = true;
    QString error;
    QVERIFY2(store.open(blueprint, layout, found, error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(!found);
    QVERIFY(layout.positions.isEmpty());
    QCOMPARE(layout.center, QPointF(0, 0));
    QCOMPARE(layout.zoom, 1.0);

    const auto expected = sampleLayout();
    QVERIFY2(store.save(expected, error), qPrintable(error));

    BlueprintV2Layout loaded;
    bool loadedFound = false;
    QVERIFY2(store.open(blueprint, loaded, loadedFound, error), qPrintable(error));
    QVERIFY(loadedFound);
    QCOMPARE(loaded.positions, expected.positions);
    QCOMPARE(loaded.center, expected.center);
    QCOMPARE(loaded.zoom, expected.zoom);
}

void BlueprintV2LayoutStoreTest::numericCoordinatesRoundTripExactly()
{
    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);

    BlueprintV2Layout layout;
    layout.positions = {
        {"a", {0.1, -0.1}},
        {"b", {1.0 / 3.0, -2.0 / 3.0}},
        {"c", {1234567.25, -9876543.75}},
    };
    layout.center = {0.2 + 0.1, 1e6};
    layout.zoom = 0.1 + 0.2;
    QVERIFY2(store.save(layout, error), qPrintable(error));

    BlueprintV2Layout loaded;
    bool loadedFound = false;
    QVERIFY2(store.open(blueprint, loaded, loadedFound, error), qPrintable(error));
    QVERIFY(loadedFound);
    QCOMPARE(loaded.positions.size(), layout.positions.size());
    for (auto entry = layout.positions.cbegin(); entry != layout.positions.cend(); ++entry) {
        QVERIFY(loaded.positions.contains(entry.key()));
        QCOMPARE(loaded.positions.value(entry.key()).x(), entry->x());
        QCOMPARE(loaded.positions.value(entry.key()).y(), entry->y());
    }
    QCOMPARE(loaded.center.x(), layout.center.x());
    QCOMPARE(loaded.center.y(), layout.center.y());
    QCOMPARE(loaded.zoom, layout.zoom);
}

void BlueprintV2LayoutStoreTest::whitespaceAndControlIdsRoundTrip()
{
    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);

    BlueprintV2Layout layout;
    layout.positions = {
        {"  padded  ", {1.5, -2.5}},
        {"line\nbreak", {3.0, 4.0}},
        {"\t tab", {5.0, 6.0}},
        {"trailing ", {7.0, 8.0}},
    };
    layout.center = {0.0, 0.0};
    layout.zoom = 1.0;
    QVERIFY2(store.save(layout, error), qPrintable(error));

    BlueprintV2Layout loaded;
    bool loadedFound = false;
    QVERIFY2(store.open(blueprint, loaded, loadedFound, error), qPrintable(error));
    QVERIFY(loadedFound);
    QCOMPARE(loaded.positions.size(), layout.positions.size());
    for (auto entry = layout.positions.cbegin(); entry != layout.positions.cend(); ++entry) {
        QVERIFY(loaded.positions.contains(entry.key()));
        QCOMPARE(loaded.positions.value(entry.key()), entry.value());
    }
}

void BlueprintV2LayoutStoreTest::serializationIsDeterministicAndSorted()
{
    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);

    BlueprintV2Layout layout;
    layout.positions = {{"zeta", {2, 2}}, {"alpha", {1, 1}}, {"mid", {3, 3}}};
    layout.center = {5, 6};
    layout.zoom = 2.0;
    QVERIFY2(store.save(layout, error), qPrintable(error));
    const QString path = BlueprintV2LayoutStore::pathForBlueprint(blueprint);
    const QByteArray first = read(path);
    QVERIFY(!first.isEmpty());
    QVERIFY2(store.save(layout, error), qPrintable(error));
    QCOMPARE(read(path), first);

    const QJsonArray positions = QJsonDocument::fromJson(first).object().value("positions").toArray();
    QStringList ids;
    for (const QJsonValue &value : positions)
        ids.append(value.toObject().value("id").toString());
    QCOMPARE(ids, QStringList({"alpha", "mid", "zeta"}));
}

void BlueprintV2LayoutStoreTest::corruptLayoutsFailClosedAndDisableSaving_data()
{
    QTest::addColumn<QByteArray>("bytes");
    const QJsonObject goodCenter = ctr(0.0, 0.0);

    QTest::newRow("invalid-json") << QByteArray("{");
    QTest::newRow("non-object") << QByteArray("[]");
    QTest::newRow("unsupported-version") << doc(2, goodCenter, 1.0, QJsonArray{});
    QTest::newRow("string-version") << QJsonDocument(QJsonObject{{"schemaVersion", "1"},
                                                                  {"center", goodCenter},
                                                                  {"zoom", 1.0},
                                                                  {"positions", QJsonArray{}}})
                                           .toJson(QJsonDocument::Compact);
    QTest::newRow("missing-center") << QJsonDocument(QJsonObject{{"schemaVersion", 1},
                                                                 {"zoom", 1.0},
                                                                 {"positions", QJsonArray{}}})
                                           .toJson(QJsonDocument::Compact);
    QTest::newRow("center-non-object") << doc(1, 0.0, 1.0, QJsonArray{});
    QTest::newRow("center-missing-y") << doc(1, QJsonObject{{"x", 0.0}}, 1.0, QJsonArray{});
    QTest::newRow("zoom-string") << doc(1, goodCenter, "1", QJsonArray{});
    QTest::newRow("positions-object") << doc(1, goodCenter, 1.0, QJsonObject{});
    QTest::newRow("position-non-object") << doc(1, goodCenter, 1.0, QJsonArray{1});
    QTest::newRow("position-missing-id") << doc(1, goodCenter, 1.0, QJsonArray{QJsonObject{{"x", 1.0}, {"y", 2.0}}});
    QTest::newRow("position-string-x") << doc(1, goodCenter, 1.0, QJsonArray{QJsonObject{{"id", "a"}, {"x", "1"}, {"y", 2.0}}});
    QTest::newRow("bad-id-empty") << doc(1, goodCenter, 1.0, QJsonArray{pos("", 1.0, 2.0)});
    QTest::newRow("bad-id-too-long") << doc(1, goodCenter, 1.0, QJsonArray{pos(QString(4097, 'x'), 1.0, 2.0)});
    QTest::newRow("zoom-zero") << doc(1, goodCenter, 0.0, QJsonArray{});
    QTest::newRow("zoom-too-large") << doc(1, goodCenter, 10000.0, QJsonArray{});
    QTest::newRow("coordinate-too-large") << doc(1, goodCenter, 1.0, QJsonArray{pos("a", 1.0e8, 0.0)});
    QTest::newRow("coordinate-overflow")
        << QByteArray("{\"schemaVersion\":1,\"center\":{\"x\":0,\"y\":0},\"zoom\":1,"
                      "\"positions\":[{\"id\":\"a\",\"x\":1e999,\"y\":0}]}");
    QTest::newRow("center-overflow")
        << QByteArray("{\"schemaVersion\":1,\"center\":{\"x\":1e999,\"y\":0},\"zoom\":1,\"positions\":[]}");
}

void BlueprintV2LayoutStoreTest::corruptLayoutsFailClosedAndDisableSaving()
{
    QFETCH(QByteArray, bytes);
    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    writeLayoutFile(blueprint, bytes);

    BlueprintV2LayoutStore store;
    BlueprintV2Layout layout = sampleLayout();
    bool found = true;
    QString error;
    QVERIFY(!store.open(blueprint, layout, found, error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!found);
    QVERIFY(layout.positions.isEmpty());
    QCOMPARE(layout.center, QPointF(0, 0));
    QCOMPARE(layout.zoom, 1.0);
    // A failed open leaves the store closed: saving stays disabled.
    QVERIFY(!store.save(sampleLayout(), error));
}

void BlueprintV2LayoutStoreTest::ambiguousNodeIdsAreOmitted()
{
    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    writeLayoutFile(blueprint,
                    doc(1, ctr(0.0, 0.0), 1.0,
                        QJsonArray{pos("dup", 1.0, 2.0),
                                   pos("keep", 3.0, 4.0),
                                   pos("dup", 9.0, 9.0),
                                   pos("also", 5.0, 6.0),
                                   pos("dup", 7.0, 8.0)}));

    BlueprintV2LayoutStore store;
    BlueprintV2Layout layout;
    bool found = false;
    QString error;
    QVERIFY2(store.open(blueprint, layout, found, error), qPrintable(error));
    QVERIFY(found);
    QCOMPARE(layout.positions.size(), 2);
    QVERIFY(!layout.positions.contains("dup"));
    QCOMPARE(layout.positions.value("keep"), QPointF(3.0, 4.0));
    QCOMPARE(layout.positions.value("also"), QPointF(5.0, 6.0));
}

void BlueprintV2LayoutStoreTest::externalCreateEditDeleteConflictRequiresReopen()
{
    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    const auto layout = sampleLayout();

    // External create after a "missing" baseline.
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);
    writeLayoutFile(blueprint, doc(1, ctr(0.0, 0.0), 1.0, QJsonArray{}));
    QVERIFY(!store.save(layout, error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!store.save(layout, error)); // Stays disabled after a conflict.

    // Reopen establishes a fresh baseline; saving succeeds.
    QVERIFY2(store.open(blueprint, opened, found, error), qPrintable(error));
    QVERIFY(found);
    QVERIFY2(store.save(layout, error), qPrintable(error));

    // External edit after an existing baseline.
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(found);
    writeLayoutFile(blueprint, doc(1, ctr(1.0, 2.0), 2.0, QJsonArray{pos("a", 1.0, 1.0)}));
    QVERIFY(!store.save(layout, error));

    // External delete after an existing baseline.
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(found);
    QVERIFY(QFile::remove(BlueprintV2LayoutStore::pathForBlueprint(blueprint)));
    QVERIFY(!store.save(layout, error));
}

void BlueprintV2LayoutStoreTest::saveIsDisabledUntilSuccessfulOpen()
{
    BlueprintV2LayoutStore store;
    QString error;
    QVERIFY(!store.save(sampleLayout(), error));
    QVERIFY(!error.isEmpty());

    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    writeLayoutFile(blueprint, QByteArray("{"));
    BlueprintV2Layout layout;
    bool found = false;
    QVERIFY(!store.open(blueprint, layout, found, error));
    QVERIFY(!store.save(sampleLayout(), error));

    QVERIFY(QFile::remove(BlueprintV2LayoutStore::pathForBlueprint(blueprint)));
    QVERIFY(store.open(blueprint, layout, found, error));
    QVERIFY(!found);
    QVERIFY2(store.save(sampleLayout(), error), qPrintable(error));
}

void BlueprintV2LayoutStoreTest::cooperatingWriterLockBlocksSaveAndDoesNotOverwrite()
{
    QTemporaryDir temp;
    const QString blueprint = temp.filePath(QStringLiteral("blueprint.json"));
    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);

    const QString lockPath = BlueprintV2LayoutStore::pathForBlueprint(blueprint) + QStringLiteral(".lock");
    QVERIFY(QDir().mkpath(QFileInfo(lockPath).absolutePath()));

    // A separate process holds a real QLockFile (the same mechanism a concurrent
    // writer uses), so the store observes genuine cross-process lock contention.
    QProcess holder;
    holder.start(QCoreApplication::applicationFilePath(),
                 {QStringLiteral("--hold-lock"), lockPath});
    QVERIFY2(holder.waitForStarted(), qPrintable(holder.errorString()));
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(lockPath), 5000);

    QVERIFY(!store.save(sampleLayout(), error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!QFile::exists(BlueprintV2LayoutStore::pathForBlueprint(blueprint))); // Nothing was written.

    // The helper exits cleanly, releasing the lock.
    QVERIFY(holder.waitForFinished(10000));
    QVERIFY(!QFile::exists(lockPath));

    // The store closed on the conflict; reopening re-enables saving.
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);
    QVERIFY2(store.save(sampleLayout(), error), qPrintable(error));
}

void BlueprintV2LayoutStoreTest::layoutLivesInAppLocalDataAndNeverWritesSemanticBytes()
{
    QTemporaryDir temp;
    const QString project = temp.filePath(QStringLiteral("project"));
    QVERIFY(QDir().mkpath(project));
    const QString blueprint = QDir(project).filePath(QStringLiteral("blueprint.json"));
    write(blueprint, QByteArray("semantic bytes"));
    const QStringList before = QDir(project).entryList(QDir::Files);

    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    const auto expected = sampleLayout();
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);
    QVERIFY2(store.save(expected, error), qPrintable(error));

    // The blueprint directory and semantic bytes are untouched.
    QCOMPARE(QDir(project).entryList(QDir::Files), before);
    QCOMPARE(read(blueprint), QByteArray("semantic bytes"));

    // The layout lives only under AppLocalDataLocation.
    const QDir layouts(layoutsRoot());
    const QStringList files = layouts.entryList({"*.json"}, QDir::Files);
    QCOMPARE(files.size(), 1);

    BlueprintV2Layout loaded;
    bool loadedFound = false;
    QVERIFY2(store.open(blueprint, loaded, loadedFound, error), qPrintable(error));
    QVERIFY(loadedFound);
    QCOMPARE(loaded.positions, expected.positions);
    QCOMPARE(loaded.center, expected.center);
    QCOMPARE(loaded.zoom, expected.zoom);
}

void BlueprintV2LayoutStoreTest::unusualAndEquivalentBlueprintPathsMapStably()
{
    QTemporaryDir temp;
    const QString directory = temp.filePath(QStringLiteral("my dir"));
    QVERIFY(QDir().mkpath(directory));
    const QString blueprint = QDir(directory).filePath(QStringLiteral("蓝 图.blueprint.json"));

    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    const auto expected = sampleLayout();
    QVERIFY(store.open(blueprint, opened, found, error));
    QVERIFY(!found);
    QVERIFY2(store.save(expected, error), qPrintable(error));

    // No layout file is written beside the blueprint, even for an unusual path.
    QVERIFY(QDir(directory).entryList(QDir::Files).isEmpty());
    QVERIFY(QFile::exists(BlueprintV2LayoutStore::pathForBlueprint(blueprint)));

#ifdef Q_OS_WIN
    // Paths that differ only by case map to the same external layout file.
    const QString differentlyCased = blueprint.toUpper();
    QCOMPARE(BlueprintV2LayoutStore::pathForBlueprint(differentlyCased), BlueprintV2LayoutStore::pathForBlueprint(blueprint));
    BlueprintV2Layout loaded;
    bool loadedFound = false;
    QVERIFY2(store.open(differentlyCased, loaded, loadedFound, error), qPrintable(error));
    QVERIFY(loadedFound);
    QCOMPARE(loaded.positions, expected.positions);
#endif
}

void BlueprintV2LayoutStoreTest::symlinkAliasesShareOneLayout()
{
#ifdef Q_OS_WIN
    QTemporaryDir real;
    QVERIFY(real.isValid());
    write(real.filePath(QStringLiteral("blueprint.json")), QByteArray("semantic"));
    const QString realBlueprint = real.filePath(QStringLiteral("blueprint.json"));

    QTemporaryDir links;
    QVERIFY(links.isValid());
    const QString junction = links.filePath(QStringLiteral("alias"));
    QProcess process;
    process.start(QStringLiteral("cmd.exe"),
                  {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                   QDir::toNativeSeparators(junction), QDir::toNativeSeparators(real.path())});
    QVERIFY(process.waitForFinished());
    if (process.exitCode() != 0)
        QSKIP("Windows junction creation unavailable");
    const QString aliasBlueprint = QDir(junction).filePath(QStringLiteral("blueprint.json"));

    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    const auto expected = sampleLayout();
    QVERIFY(store.open(realBlueprint, opened, found, error));
    QVERIFY(!found);
    QVERIFY2(store.save(expected, error), qPrintable(error));

    // Independent OS-level check: the junction resolves to the real file.
    QCOMPARE(resolveCanonicalPath(aliasBlueprint), resolveCanonicalPath(realBlueprint));
    // The alias resolves to the same canonical file, hence the same layout.
    QCOMPARE(BlueprintV2LayoutStore::pathForBlueprint(aliasBlueprint),
             BlueprintV2LayoutStore::pathForBlueprint(realBlueprint));
    BlueprintV2Layout loaded;
    bool loadedFound = false;
    QVERIFY2(store.open(aliasBlueprint, loaded, loadedFound, error), qPrintable(error));
    QVERIFY(loadedFound);
    QCOMPARE(loaded.positions, expected.positions);

    // Remove only the junction, never recursively its target.
    const QString native = QDir::toNativeSeparators(junction);
    QVERIFY(RemoveDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16())));
#else
    QSKIP("Junction aliasing test requires Windows");
#endif
}

void BlueprintV2LayoutStoreTest::storagePathProtectionRejectsJunctionAndInsideStorage()
{
    QTemporaryDir project;
    QVERIFY(project.isValid());
    const QString blueprint = project.filePath(QStringLiteral("blueprint.json"));

    // A blueprint whose canonical path is inside the layout storage directory.
    const QString inside = QDir(layoutsRoot()).filePath(QStringLiteral("nested/blueprint.json"));
    {
        BlueprintV2LayoutStore store;
        BlueprintV2Layout opened;
        bool found = false;
        QString error;
        QVERIFY(!store.open(inside, opened, found, error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.save(sampleLayout(), error));
    }

#ifdef Q_OS_WIN
    // After a successful open, the storage directory is replaced by a junction
    // into the blueprint project; save() must refuse to write through it.
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QVERIFY(QDir().mkpath(base));
    removePathSafely(layoutsRoot());
    {
        BlueprintV2LayoutStore store;
        BlueprintV2Layout opened;
        bool found = false;
        QString error;
        QVERIFY(store.open(blueprint, opened, found, error));
        QVERIFY(!found);

        QProcess process;
        process.start(QStringLiteral("cmd.exe"),
                      {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                       QDir::toNativeSeparators(layoutsRoot()), QDir::toNativeSeparators(project.path())});
        QVERIFY(process.waitForFinished());
        if (process.exitCode() != 0)
            QSKIP("Windows junction creation unavailable");

        QVERIFY(!store.save(sampleLayout(), error));
        QVERIFY(!error.isEmpty());
        QVERIFY(QDir(project.path()).entryList(QDir::Files).isEmpty());
    }
    const QString native = QDir::toNativeSeparators(layoutsRoot());
    QVERIFY(RemoveDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16())));
#else
    Q_UNUSED(blueprint);
#endif
}

void BlueprintV2LayoutStoreTest::layoutStorageInsideBlueprintProjectDirectoryIsRejected()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QVERIFY(!base.isEmpty());

    // Blueprint directly inside AppLocalDataLocation: the storage directory is a
    // subdirectory of the blueprint's containing directory.
    {
        const QString blueprint = QDir(base).filePath(QStringLiteral("blueprint.json"));
        BlueprintV2LayoutStore store;
        BlueprintV2Layout opened;
        bool found = false;
        QString error;
        QVERIFY(!store.open(blueprint, opened, found, error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.save(sampleLayout(), error));
    }

    // Blueprint in an ancestor of AppLocalDataLocation.
    {
        const QString blueprint = QDir(base).filePath(QStringLiteral("../blueprint.json"));
        BlueprintV2LayoutStore store;
        BlueprintV2Layout opened;
        bool found = false;
        QString error;
        QVERIFY(!store.open(blueprint, opened, found, error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.save(sampleLayout(), error));
    }
}

void BlueprintV2LayoutStoreTest::danglingJunctionInStoragePathIsRejected()
{
#ifdef Q_OS_WIN
    QTemporaryDir project;
    QVERIFY(project.isValid());
    const QString blueprint = project.filePath(QStringLiteral("blueprint.json"));

    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QVERIFY(QDir().mkpath(base));
    removePathSafely(layoutsRoot());

    QTemporaryDir target;
    QVERIFY(target.isValid());
    {
        QProcess process;
        process.start(QStringLiteral("cmd.exe"),
                      {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                       QDir::toNativeSeparators(layoutsRoot()), QDir::toNativeSeparators(target.path())});
        QVERIFY(process.waitForFinished());
        if (process.exitCode() != 0)
            QSKIP("Windows junction creation unavailable");
    }
    // Remove the target so the junction dangles; the reparse point still exists.
    QVERIFY(QDir(target.path()).removeRecursively());

    BlueprintV2LayoutStore store;
    BlueprintV2Layout opened;
    bool found = false;
    QString error;
    QVERIFY(!store.open(blueprint, opened, found, error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!store.save(sampleLayout(), error));

    const QString native = QDir::toNativeSeparators(layoutsRoot());
    QVERIFY(RemoveDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16())));
#else
    QSKIP("Dangling junction test requires Windows");
#endif
}

#include "tst_blueprint_v2_layout.moc"

// The helper mode lets the cooperating-lock test spawn this same binary to hold
// a real QLockFile in a separate process, providing genuine cross-process
// contention without a dedicated helper executable.
int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--hold-lock")) {
        QLockFile lock(QString::fromLocal8Bit(argv[2]));
        if (!lock.tryLock(0))
            return 2;
        QTimer::singleShot(3000, &app, [&app] { app.quit(); });
        return app.exec();
    }
    BlueprintV2LayoutStoreTest test;
    return QTest::qExec(&test, argc, argv);
}
