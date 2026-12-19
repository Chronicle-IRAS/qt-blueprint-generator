#pragma once

#include "app/blueprint_v2_view.h"
#include "app/main_window.h"
#include "generation/blueprint_v2_runtime.h"

#include <QCryptographicHash>
#include <QFile>
#include <QGraphicsItem>
#include <QGraphicsView>
#include <QJsonDocument>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

namespace EditorFixture {
inline QString path(const QString &name)
{
    return QDir(QStringLiteral(V2_GENERATION_FIXTURE_DIR)).filePath(name);
}

inline QByteArray read(const QString &file)
{
    QFile input(file);
    return input.open(QIODevice::ReadOnly) ? input.readAll() : QByteArray{};
}

inline bool open(MainWindow &window, const QString &directory)
{
    window.setV2ReaderConfiguration(QStringLiteral(V2_NODE_EXECUTABLE), QStringLiteral(V2_READER_ENTRY), 25000);
    QSignalSpy loaded(&window, &MainWindow::v2LoadFinished);
    QSignalSpy compiled(&window, &MainWindow::v2CompileFinished);
    window.openV2Project(directory, path("trust.json"));
    return (!loaded.isEmpty() || loaded.wait(30000)) && loaded.first().first().toBool()
        && (!compiled.isEmpty() || compiled.wait(30000)) && compiled.first().first().toBool();
}

inline bool install(MainWindow &window, const QString &directory)
{
    return QFile::copy(path("blueprint.json"), QDir(directory).filePath("blueprint.json"))
        && open(window, directory);
}

inline bool selectNode(MainWindow &window, int index)
{
    auto *scene = window.v2View()->graphicsView()->scene();
    scene->clearSelection();
    for (auto *item : scene->items())
        if (item->data(0).isValid() && item->data(0).toInt() == index)
            item->setSelected(true);
    return window.v2View()->selectedSourceIndex() == index;
}

inline bool removeEdge(MainWindow &window)
{
    const auto first = QJsonDocument::fromJson(window.v2AcceptedSourceText().toUtf8())
                           .object()["edges"].toArray().first().toObject();
    QSignalSpy preview(&window, &MainWindow::v2PreviewFinished);
    window.v2View()->topologyRequested({QJsonObject{{"kind", "remove-edge"}, {"edgeId", first["id"]}}});
    return (!preview.isEmpty() || preview.wait(30000)) && preview.first().first().toBool();
}

// Derive the actual Runtime contract from the Reader, without a test-only
// getter on MainWindow or a dependency on the retired editor's document.
inline std::optional<BlueprintV2Runtime::Plan> runtimePlan()
{
    const auto raw = read(path("blueprint.json"));
    const QString digest = QString::fromLatin1(QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex());
    QJsonObject query{{"protocolVersion", 2}, {"requestId", "fixture"}, {"operation", "compile"},
                      {"sourceText", QString::fromUtf8(raw)}, {"expectedSha256", digest},
                      {"registry", QJsonDocument::fromJson(read(path("trust.json"))).object()}};
    QProcess child;
    child.start(QStringLiteral(V2_NODE_EXECUTABLE), QStringList{QStringLiteral(V2_READER_ENTRY)});
    if (!child.waitForStarted()) return {};
    child.write(QJsonDocument(query).toJson(QJsonDocument::Compact));
    child.closeWriteChannel();
    if (!child.waitForFinished(30000) || child.exitCode() != 0) return {};
    return BlueprintV2Runtime::parseCompileReply(
        QJsonDocument::fromJson(child.readAllStandardOutput()).object(), digest);
}
} // namespace EditorFixture
