#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <algorithm>

struct BlueprintV2CatalogNode
{
    QString typeId;
    QString displayName;
    QString category;
    QString pluginId;
};

struct BlueprintV2IncidentEdgeInfo
{
    QString edgeId;
    QString sourceNodeId;
    QString sourcePortId;
    QString targetNodeId;
    QString targetPortId;
};

struct BlueprintV2DeletePlan
{
    QJsonArray edits;
    QVector<BlueprintV2IncidentEdgeInfo> incidentEdges;
    QStringList deletedNodeIds;
    QVector<BlueprintV2IncidentEdgeInfo> standaloneEdges;
};

namespace BlueprintV2CanvasHelpers {

inline constexpr char NodeTypeMimeType[] = "application/x-blueprint-v2-node-type";

inline QVector<BlueprintV2CatalogNode> parseCatalogNodes(const QJsonArray &nodes,
                                                       const QString &fallbackCategory = QStringLiteral("General"))
{
    QVector<BlueprintV2CatalogNode> result;
    result.reserve(nodes.size());
    for (const QJsonValue &value : nodes) {
        if (!value.isObject()) {
            continue;
        }
        const QJsonObject obj = value.toObject();
        const QString typeId = obj.value(QStringLiteral("typeId")).toString().trimmed();
        if (typeId.isEmpty()) {
            continue;
        }
        QString displayName = obj.value(QStringLiteral("displayName")).toString().trimmed();
        if (displayName.isEmpty()) {
            displayName = typeId;
        }
        QString category = obj.value(QStringLiteral("category")).toString().trimmed();
        if (category.isEmpty()) {
            category = fallbackCategory;
        }
        const QString pluginId = obj.value(QStringLiteral("pluginId")).toString().trimmed();
        result.append(BlueprintV2CatalogNode{typeId, displayName, category, pluginId});
    }
    std::stable_sort(result.begin(), result.end(), [](const BlueprintV2CatalogNode &lhs,
                                                      const BlueprintV2CatalogNode &rhs) {
        const int catCmp = QString::compare(lhs.category, rhs.category, Qt::CaseInsensitive);
        if (catCmp != 0) {
            return catCmp < 0;
        }
        const int nameCmp = QString::compare(lhs.displayName, rhs.displayName, Qt::CaseInsensitive);
        if (nameCmp != 0) {
            return nameCmp < 0;
        }
        return lhs.typeId < rhs.typeId;
    });
    return result;
}

inline QStringList catalogCategories(const QVector<BlueprintV2CatalogNode> &nodes)
{
    QStringList categories;
    QSet<QString> seen;
    for (const BlueprintV2CatalogNode &node : nodes) {
        if (!node.category.isEmpty() && !seen.contains(node.category)) {
            seen.insert(node.category);
            categories.append(node.category);
        }
    }
    std::sort(categories.begin(), categories.end(), [](const QString &lhs, const QString &rhs) {
        return QString::compare(lhs, rhs, Qt::CaseInsensitive) < 0;
    });
    return categories;
}

inline QVector<BlueprintV2CatalogNode> filterCatalogNodes(const QVector<BlueprintV2CatalogNode> &nodes,
                                                        const QString &categoryFilter,
                                                        const QString &searchText)
{
    const QString query = searchText.trimmed();
    QVector<BlueprintV2CatalogNode> filtered;
    filtered.reserve(nodes.size());
    for (const BlueprintV2CatalogNode &node : nodes) {
        if (!categoryFilter.isEmpty() && node.category != categoryFilter) {
            continue;
        }
        if (!query.isEmpty()) {
            const bool matches = node.displayName.contains(query, Qt::CaseInsensitive)
                                 || node.typeId.contains(query, Qt::CaseInsensitive)
                                 || node.category.contains(query, Qt::CaseInsensitive)
                                 || node.pluginId.contains(query, Qt::CaseInsensitive);
            if (!matches) {
                continue;
            }
        }
        filtered.append(node);
    }
    return filtered;
}

inline QString resolveSingleUnitId(const QJsonObject &readResult, const QString &catalogUnitId)
{
    if (!catalogUnitId.trimmed().isEmpty()) {
        return catalogUnitId.trimmed();
    }
    const QJsonArray units = readResult.value(QStringLiteral("document"))
                                 .toObject()
                                 .value(QStringLiteral("units"))
                                 .toArray();
    if (units.size() == 1) {
        return units.at(0).toObject().value(QStringLiteral("id")).toString().trimmed();
    }
    return {};
}

inline QSet<QString> collectExistingNodeIds(const QJsonObject &readResult)
{
    QSet<QString> ids;
    const QJsonArray viewNodes = readResult.value(QStringLiteral("nodes")).toArray();
    for (const QJsonValue &value : viewNodes) {
        const QString id = value.toObject().value(QStringLiteral("nodeId")).toString();
        if (!id.isEmpty()) {
            ids.insert(id);
        }
    }
    const QJsonArray docNodes = readResult.value(QStringLiteral("document"))
                                    .toObject()
                                    .value(QStringLiteral("nodes"))
                                    .toArray();
    for (const QJsonValue &value : docNodes) {
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        if (!id.isEmpty()) {
            ids.insert(id);
        }
    }
    return ids;
}

inline QSet<QString> collectExistingEdgeIds(const QJsonObject &readResult)
{
    QSet<QString> ids;
    const QJsonObject doc = readResult.value(QStringLiteral("document")).toObject();
    for (const QJsonValue &value : doc.value(QStringLiteral("edges")).toArray()) {
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        if (!id.isEmpty()) {
            ids.insert(id);
        }
    }
    for (const QJsonValue &value : doc.value(QStringLiteral("channels")).toArray()) {
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        if (!id.isEmpty()) {
            ids.insert(id);
        }
    }
    return ids;
}

inline QString normalizeNodeIdBase(const QString &typeId)
{
    const qsizetype slash = typeId.lastIndexOf(QLatin1Char('/'));
    QString tail = slash >= 0 ? typeId.mid(slash + 1) : typeId;
    const qsizetype atSign = tail.indexOf(QLatin1Char('@'));
    if (atSign >= 0) {
        tail = tail.left(atSign);
    }
    QString slug;
    slug.reserve(std::min<qsizetype>(tail.size(), 128));
    bool previousDash = false;
    for (const QChar c : tail.toLower()) {
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z'))
            || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))) {
            slug.append(c);
            previousDash = false;
        } else if (!slug.isEmpty() && !previousDash) {
            slug.append(QLatin1Char('-'));
            previousDash = true;
        }
        if (slug.size() >= 128) {
            break;
        }
    }
    while (slug.endsWith(QLatin1Char('-'))) {
        slug.chop(1);
    }
    if (slug.isEmpty()) {
        return QStringLiteral("node");
    }
    return slug;
}

inline QString generateNextNodeId(const QString &typeId, const QSet<QString> &existingIds)
{
    const QString base = normalizeNodeIdBase(typeId);
    if (!existingIds.contains(base)) {
        return base;
    }
    for (int number = 2;; ++number) {
        const QString candidate = QStringLiteral("%1-%2").arg(base).arg(number);
        if (!existingIds.contains(candidate)) {
            return candidate;
        }
    }
}

inline QString generateNextEdgeId(const QSet<QString> &existingIds)
{
    for (int number = 1;; ++number) {
        const QString candidate = QStringLiteral("edge-%1").arg(number);
        if (!existingIds.contains(candidate)) {
            return candidate;
        }
    }
}

inline QJsonObject makeAddNodeEdit(const QString &nodeId,
                                   const QString &typeId,
                                   const QString &unitId,
                                   const QJsonObject &properties = {})
{
    QJsonObject edit{
        {QStringLiteral("kind"), QStringLiteral("add-node")},
        {QStringLiteral("nodeId"), nodeId},
        {QStringLiteral("typeId"), typeId},
        {QStringLiteral("unitId"), unitId},
    };
    if (!properties.isEmpty()) {
        edit.insert(QStringLiteral("properties"), properties);
    }
    return edit;
}

inline QJsonObject makeRemoveNodeEdit(const QString &nodeId, const QJsonArray &edgeIds)
{
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("remove-node")},
        {QStringLiteral("nodeId"), nodeId},
        {QStringLiteral("edgeIds"), edgeIds},
    };
}

inline QJsonObject makeAddEdgeEdit(const QString &edgeId,
                                   const QString &fromNodeId,
                                   const QString &fromPortId,
                                   const QString &toNodeId,
                                   const QString &toPortId)
{
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("add-edge")},
        {QStringLiteral("edgeId"), edgeId},
        {QStringLiteral("from"), QJsonObject{
                                     {QStringLiteral("nodeId"), fromNodeId},
                                     {QStringLiteral("portId"), fromPortId},
                                 }},
        {QStringLiteral("to"), QJsonObject{
                                   {QStringLiteral("nodeId"), toNodeId},
                                   {QStringLiteral("portId"), toPortId},
                               }},
    };
}

inline QJsonObject makeRemoveEdgeEdit(const QString &edgeId)
{
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("remove-edge")},
        {QStringLiteral("edgeId"), edgeId},
    };
}

inline BlueprintV2DeletePlan buildDeletePlan(const QJsonObject &readResult,
                                             const QVector<int> &selectedNodeSourceIndices,
                                             const QStringList &selectedEdgeIds)
{
    BlueprintV2DeletePlan plan;
    const QJsonArray viewNodes = readResult.value(QStringLiteral("nodes")).toArray();

    QVector<int> sortedIndices = selectedNodeSourceIndices;
    std::sort(sortedIndices.begin(), sortedIndices.end());
    sortedIndices.erase(std::unique(sortedIndices.begin(), sortedIndices.end()), sortedIndices.end());

    QSet<QString> deletedNodeSet;
    for (int sourceIndex : sortedIndices) {
        if (sourceIndex < 0 || sourceIndex >= viewNodes.size()) {
            continue;
        }
        const QString nodeId = viewNodes.at(sourceIndex).toObject().value(QStringLiteral("nodeId")).toString();
        if (nodeId.isEmpty() || deletedNodeSet.contains(nodeId)) {
            continue;
        }
        deletedNodeSet.insert(nodeId);
        plan.deletedNodeIds.append(nodeId);
    }

    QVector<BlueprintV2IncidentEdgeInfo> remainingEdges;
    const QJsonArray docEdges = readResult.value(QStringLiteral("document"))
                                    .toObject()
                                    .value(QStringLiteral("edges"))
                                    .toArray();
    remainingEdges.reserve(docEdges.size());
    for (const QJsonValue &value : docEdges) {
        if (!value.isObject()) {
            continue;
        }
        const QJsonObject edge = value.toObject();
        const QString edgeId = edge.value(QStringLiteral("id")).toString();
        if (edgeId.isEmpty()) {
            continue;
        }
        const QJsonObject src = edge.value(QStringLiteral("source")).toObject();
        const QJsonObject dst = edge.value(QStringLiteral("target")).toObject();
        remainingEdges.append(BlueprintV2IncidentEdgeInfo{
            edgeId,
            src.value(QStringLiteral("nodeId")).toString(),
            src.value(QStringLiteral("portId")).toString(),
            dst.value(QStringLiteral("nodeId")).toString(),
            dst.value(QStringLiteral("portId")).toString(),
        });
    }

    // Collect every edge incident to any deleted node (for explicit confirmation UI).
    QSet<QString> incidentEdgeIdSet;
    for (const BlueprintV2IncidentEdgeInfo &edge : remainingEdges) {
        if (deletedNodeSet.contains(edge.sourceNodeId) || deletedNodeSet.contains(edge.targetNodeId)) {
            if (!incidentEdgeIdSet.contains(edge.edgeId)) {
                incidentEdgeIdSet.insert(edge.edgeId);
                plan.incidentEdges.append(edge);
            }
        }
    }

    // Step 1: emit standalone remove-edge edits for selected edges not already removed with deleted nodes.
    QSet<QString> removedEdgeIds;
    for (const QString &edgeId : selectedEdgeIds) {
        if (edgeId.isEmpty() || removedEdgeIds.contains(edgeId) || incidentEdgeIdSet.contains(edgeId)) {
            continue;
        }
        const auto selected = std::find_if(remainingEdges.cbegin(), remainingEdges.cend(),
                                           [&](const BlueprintV2IncidentEdgeInfo &edge) {
                                               return edge.edgeId == edgeId;
                                           });
        if (selected == remainingEdges.cend()) {
            continue;
        }
        removedEdgeIds.insert(edgeId);
        plan.standaloneEdges.append(*selected);
        plan.edits.append(makeRemoveEdgeEdit(edgeId));
    }

    remainingEdges.erase(std::remove_if(remainingEdges.begin(), remainingEdges.end(),
                                        [&](const BlueprintV2IncidentEdgeInfo &edge) {
                                            return removedEdgeIds.contains(edge.edgeId);
                                        }),
                         remainingEdges.end());

    // Step 2: emit remove-node edits in order, computing exact remaining incident edge IDs at each step.
    for (const QString &nodeId : plan.deletedNodeIds) {
        QJsonArray stepIncidentEdgeIds;
        QSet<QString> stepEdgeSet;
        for (const BlueprintV2IncidentEdgeInfo &edge : remainingEdges) {
            if (edge.sourceNodeId == nodeId || edge.targetNodeId == nodeId) {
                if (!stepEdgeSet.contains(edge.edgeId)) {
                    stepEdgeSet.insert(edge.edgeId);
                    stepIncidentEdgeIds.append(edge.edgeId);
                }
            }
        }
        plan.edits.append(makeRemoveNodeEdit(nodeId, stepIncidentEdgeIds));
        remainingEdges.erase(std::remove_if(remainingEdges.begin(), remainingEdges.end(),
                                            [&](const BlueprintV2IncidentEdgeInfo &edge) {
                                                return stepEdgeSet.contains(edge.edgeId);
                                            }),
                             remainingEdges.end());
    }

    return plan;
}

} // namespace BlueprintV2CanvasHelpers
