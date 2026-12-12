#pragma once

#include "blueprint/blueprint_document.h"

#include <QJsonObject>
#include <QString>

#include <optional>

// One-way, memory-only bridge from a trusted Blueprint v2 `compile` reply into
// the existing Schema 1 Runtime assembler input. It never writes files and it
// never accepts a target IR it cannot reproduce with RuntimeAssembler.
namespace BlueprintV2Runtime {
struct Plan
{
    BlueprintDocument document;
    QString documentSha256;
    QString coreIrSha256;
    QString unitIrSha256;
};

std::optional<Plan> parseCompileReply(const QJsonObject &reply,
                                      const QString &expectedSha256,
                                      QString *error = nullptr);
}
