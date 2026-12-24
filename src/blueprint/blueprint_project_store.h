#pragma once

#include "blueprint/blueprint_document.h"

#include <QHash>
#include <QPointF>
#include <QString>

#include <optional>

// These are visual port rows in layout.json. A v1 FlowEdge still connects two nodes.
struct BlueprintEdgeAnchors
{
    int outputIndex = 0;
    int inputIndex = 0;

    bool operator==(const BlueprintEdgeAnchors &other) const
    {
        return outputIndex == other.outputIndex && inputIndex == other.inputIndex;
    }
};

struct BlueprintProject
{
    BlueprintDocument document;
    QHash<QString, QPointF> layout;
    QHash<QString, BlueprintEdgeAnchors> edgeAnchors;

    bool operator==(const BlueprintProject &other) const
    {
        return document == other.document && layout == other.layout && edgeAnchors == other.edgeAnchors;
    }
};

class BlueprintProjectStore final
{
public:
    static std::optional<BlueprintProject> load(const QString &projectDirectory,
                                              QString *errorMessage = nullptr);
    static bool save(const QString &projectDirectory,
                     const BlueprintDocument &document,
                     const QHash<QString, QPointF> &layout,
                     QString *errorMessage = nullptr)
    {
        return save(projectDirectory, {document, layout, {}}, errorMessage);
    }
    static bool save(const QString &projectDirectory,
                     const BlueprintProject &project,
                     QString *errorMessage = nullptr);
    static bool validate(const BlueprintDocument &document,
                         const QHash<QString, QPointF> &layout,
                         QString *errorMessage = nullptr)
    {
        return validate({document, layout, {}}, errorMessage);
    }
    static bool validate(const BlueprintProject &project,
                         QString *errorMessage = nullptr);

    BlueprintProjectStore() = delete;
};
