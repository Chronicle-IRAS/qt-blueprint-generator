#pragma once

#include <QString>
#include <QStringList>

#include <optional>

struct BlueprintDocument;

namespace EditorExample {

struct Paths {
    QString project;
    QString bundle;
    QString workspace;
    QString build;
    QString exportDirectory;
};

QString sourceDigest();
bool matchesSourceDigest(const QString &digest);
bool checkParentDirectory(const QString &parent, QString *error);
bool checkOutputParentDirectory(const QString &parentDirectory, QString *error,
                                const QStringList &configuredOutputs = {});
bool isOfflineDirectory(const QString &directory);
// Only verified output directories are populated. Legacy examples may have
// a paired workspace but no recorded build or export directory identity.
std::optional<Paths> pairedPaths(const QString &project);
QString pairedWorkspace(const QString &project);
std::optional<Paths> create(const QString &parent, QString *error = nullptr);

// Call only with the validated compile result for this exact example.
bool prepareReviews(const Paths &paths, const BlueprintDocument &document,
                    const QString &sourceIdentity, QString *error = nullptr);

} // namespace EditorExample
