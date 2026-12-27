#pragma once

#include "generation/workspace_io.h"
#include <QDir>
#include <QLockFile>

namespace WorkspaceIo {
class ReviewLock final
{
public:
    ReviewLock(const QString &workspace, const QString &nodeId)
        : directory(workspace), node(nodeId), relative("reviews/" + nodeId + ".lock"),
          file(directory.filePath(relative))
    {
    }

    bool acquire(QString *error)
    {
        if (!safeId(node)) return fail(error, QStringLiteral("Invalid review node ID"));
        if (!checkPath(directory.path(), relative, error)) return false;
        if (!directory.exists("reviews")) {
            // A stale decision must not turn an empty directory into a workspace.
            QJsonObject manifest;
            if (!loadManifest(directory.path(), manifest, error)) return false;
            if (!directory.mkpath("reviews")) return fail(error, QStringLiteral("Cannot prepare review metadata directory"));
        }
        file.setStaleLockTime(5000);
        if (file.tryLock(1500)) return true;
        return fail(error, QStringLiteral("Review metadata is busy"));
    }

private:
    QDir directory;
    QString node;
    QString relative;
    QLockFile file;
};
}
