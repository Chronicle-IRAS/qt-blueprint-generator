#pragma once

#include "generation/workspace_io.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QStringList>

namespace P2GContext {

// Shared project-context boundary for the preview and the actual request.
// Use the approved snapshot only. Future providers must expose the same
// inputs for inspection before sending them, without implicit source reads.
inline QJsonObject moduleContext(QJsonObject ir, const QString &nodeId)
{
    // Keep direct public interfaces. A neighbouring module's own requirements
    // do not belong in this request or in subsequent review feedback.
    QJsonArray selected;
    for (const auto &entry : ir.value("modules").toArray()) {
        auto module = entry.toObject();
        if (module.value("id") != nodeId) continue;
        for (const auto *key : {"upstream", "downstream"}) {
            QJsonArray interfaces;
            for (const auto &edge : module.value(key).toArray()) {
                auto neighbour = edge.toObject();
                neighbour.remove("description");
                interfaces.append(neighbour);
            }
            module[key] = interfaces;
        }
        selected.append(module);
    }
    ir["modules"] = selected;
    return ir;
}

inline QStringList approvedPaths(const QJsonObject &manifest, const QString &nodeId)
{
    QStringList paths;
    const auto files = manifest.value("files").toObject();
    for (auto it = files.begin(); it != files.end(); ++it)
        if (it.value().toObject().value("nodeId") == nodeId && WorkspaceIo::ownedPath(nodeId, it.key()))
            paths.append(it.key());
    return paths;
}

inline QString generationScope()
{
    return QCoreApplication::translate("P2GContext",
        "Each online request includes the project summary, module requirements, direct interfaces, "
        "generated types and contract, and any approved module paths. "
        "Workspace implementations and chat history stay local.");
}

inline QString reworkScope()
{
    return QCoreApplication::translate("P2GContext",
        "Rework sends the project summary, module requirements, direct interfaces, generated types and contract, "
        "review summary, IDs and hashes, submitted comments and excerpts, and the latest candidate paths "
        "and contents (up to 16 KiB per file). Workspace implementations and chat history stay local.");
}

} // namespace P2GContext
