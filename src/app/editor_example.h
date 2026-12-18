#pragma once

#include <QString>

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
std::optional<Paths> create(const QString &parent, QString *error = nullptr);

// Call only with the validated compile result for this exact example.
bool prepareReviews(const Paths &paths, const BlueprintDocument &document,
                    const QString &sourceIdentity, QString *error = nullptr);

} // namespace EditorExample
