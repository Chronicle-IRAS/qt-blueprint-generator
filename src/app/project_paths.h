#pragma once

#include <QString>
#include <QList>

// Records only directories created by this operation, never files.
class ProjectPaths final {
public:
    ProjectPaths() = default;
    ProjectPaths(const ProjectPaths &) = delete;
    ProjectPaths &operator=(const ProjectPaths &) = delete;
    ~ProjectPaths();

    static QString locate(const QString &directory);
    static QString check(const QString &parent, const QString &folder);
    bool create(const QString &parent, const QString &folder, QString *error);
    QString blueprint() const { return m_root + "/blueprint"; }
    bool isCurrent() const;
    void commit();
    static QString directoryKey(const QString &blueprint);
    static QString managedRoot(const QString &blueprint);
    static bool conflictsWithBlueprint(const QString &buildDirectory);
    static bool ensureWorkspace(const QString &blueprint, const QString &candidate, QString *error);
    bool makeDirectory(const QString &absolute);
    void release() { m_created.clear(); }

private:
    QString m_root;
    QList<QPair<QString, QString>> m_created;
};
