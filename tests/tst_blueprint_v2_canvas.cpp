#include "app/blueprint_v2_canvas_helpers.h"
#include "app/blueprint_v2_layout.h"
#include "app/blueprint_v2_view.h"
#include "app/blueprint_v2_reader.h"
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include "ui/theme.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QGraphicsItem>
#include <QGraphicsLineItem>
#include <QGraphicsPathItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLineF>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest/QtTest>

#include <cmath>

namespace {

QJsonObject makePort(const QString &id,
                     const QString &name,
                     const QString &direction,
                     const QString &kind,
                     const QString &typeId)
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("direction"), direction},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("typeId"), typeId},
    };
}

QJsonObject makeNodeData(const QString &id,
                         const QString &unitId,
                         const QString &typeId,
                         const QJsonArray &ports,
                         const QJsonObject &properties = {})
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("unitId"), unitId},
        {QStringLiteral("typeId"), typeId},
        {QStringLiteral("nodeDefinitionVersion"), QStringLiteral("1.0.0")},
        {QStringLiteral("properties"), properties},
        {QStringLiteral("ports"), ports},
    };
}

QJsonObject makeReadResult(const QJsonArray &docNodes,
                           const QJsonArray &docEdges,
                           const QJsonArray &docChannels = {},
                           const QString &unitId = QStringLiteral("main"))
{
    QJsonArray viewNodes;
    for (int i = 0; i < docNodes.size(); ++i) {
        const QJsonObject data = docNodes.at(i).toObject();
        viewNodes.append(QJsonObject{
            {QStringLiteral("sourceIndex"), i},
            {QStringLiteral("nodeId"), data.value(QStringLiteral("id")).toString()},
            {QStringLiteral("unitId"), data.value(QStringLiteral("unitId")).toString()},
            {QStringLiteral("typeId"), data.value(QStringLiteral("typeId")).toString()},
            {QStringLiteral("nodeDefinitionVersion"), data.value(QStringLiteral("nodeDefinitionVersion")).toString()},
            {QStringLiteral("kind"), QStringLiteral("known")},
            {QStringLiteral("title"), data.value(QStringLiteral("id")).toString()},
            {QStringLiteral("data"), data},
        });
    }
    QJsonObject doc{
        {QStringLiteral("schemaVersion"), 2},
        {QStringLiteral("projectId"), QStringLiteral("canvas-test")},
        {QStringLiteral("projectName"), QStringLiteral("Canvas Test")},
        {QStringLiteral("pluginLocks"), QJsonArray{}},
        {QStringLiteral("units"), QJsonArray{
                                      QJsonObject{
                                          {QStringLiteral("id"), unitId},
                                          {QStringLiteral("targetId"), QStringLiteral("org.blueprint.qt/widgets")},
                                          {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
                                          {QStringLiteral("settings"), QJsonObject{}},
                                      },
                                  }},
        {QStringLiteral("nodes"), docNodes},
        {QStringLiteral("edges"), docEdges},
        {QStringLiteral("channels"), docChannels},
        {QStringLiteral("driverBindings"), QJsonArray{}},
    };
    return QJsonObject{
        {QStringLiteral("status"), QStringLiteral("read")},
        {QStringLiteral("semanticValid"), true},
        {QStringLiteral("canGenerate"), false},
        {QStringLiteral("sourceText"), QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Compact))},
        {QStringLiteral("diagnostics"), QJsonArray{}},
        {QStringLiteral("document"), doc},
        {QStringLiteral("nodes"), viewNodes},
    };
}

QJsonObject makeSampleReadResult()
{
    const QJsonArray nodes{
        makeNodeData(QStringLiteral("start"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/start"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-out"), QStringLiteral("Flow"), QStringLiteral("out"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                     }),
        makeNodeData(QStringLiteral("compute"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/logic-module"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-in"), QStringLiteral("Flow"), QStringLiteral("in"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                         makePort(QStringLiteral("flow-out"), QStringLiteral("Flow"), QStringLiteral("out"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                         makePort(QStringLiteral("msg-out"), QStringLiteral("Message"), QStringLiteral("out"),
                                  QStringLiteral("data"), QStringLiteral("org.blueprint.qt/QString@1")),
                     }),
        makeNodeData(QStringLiteral("result"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/ui-page"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-in"), QStringLiteral("Flow"), QStringLiteral("in"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                         makePort(QStringLiteral("msg-in"), QStringLiteral("Message"), QStringLiteral("in"),
                                  QStringLiteral("data"), QStringLiteral("org.blueprint.qt/QString@1")),
                     }),
        makeNodeData(QStringLiteral("isolated"), QStringLiteral("main"), QStringLiteral("org.blueprint.qt/end"),
                     QJsonArray{
                         makePort(QStringLiteral("flow-in"), QStringLiteral("Flow"), QStringLiteral("in"),
                                  QStringLiteral("control"), QStringLiteral("org.blueprint.core/control-flow@1")),
                     }),
    };
    const QJsonArray edges{
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-start-compute")},
            {QStringLiteral("kind"), QStringLiteral("control")},
            {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("start")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-out")}}},
            {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-in")}}},
        },
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-compute-result")},
            {QStringLiteral("kind"), QStringLiteral("control")},
            {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-out")}}},
            {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("result")},
                                                   {QStringLiteral("portId"), QStringLiteral("flow-in")}}},
        },
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-msg")},
            {QStringLiteral("kind"), QStringLiteral("data")},
            {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                   {QStringLiteral("portId"), QStringLiteral("msg-out")}}},
            {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("result")},
                                                   {QStringLiteral("portId"), QStringLiteral("msg-in")}}},
        },
    };
    return makeReadResult(nodes, edges);
}

QJsonArray makeSampleCatalog()
{
    return QJsonArray{
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/start")},
            {QStringLiteral("displayName"), QStringLiteral("Start Node")},
            {QStringLiteral("category"), QStringLiteral("Flow")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/end")},
            {QStringLiteral("displayName"), QStringLiteral("End Node")},
            {QStringLiteral("category"), QStringLiteral("Flow")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/logic-module")},
            {QStringLiteral("displayName"), QStringLiteral("Logic Module")},
            {QStringLiteral("category"), QStringLiteral("Logic")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
        QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("org.blueprint.qt/ui-page")},
            {QStringLiteral("displayName"), QStringLiteral("UI Page")},
            {QStringLiteral("category"), QStringLiteral("UI")},
            {QStringLiteral("pluginId"), QStringLiteral("org.blueprint.qt")},
        },
    };
}

QGraphicsRectItem *nodeItemForIndex(QGraphicsScene *scene, int sourceIndex)
{
    for (QGraphicsItem *item : scene->items()) {
        if (item->data(0).isValid() && item->data(0).toInt() == sourceIndex) {
            return dynamic_cast<QGraphicsRectItem *>(item);
        }
    }
    return nullptr;
}

QGraphicsLineItem *edgeItemForId(QGraphicsScene *scene, const QString &edgeId)
{
    for (QGraphicsItem *item : scene->items()) {
        if (auto *line = dynamic_cast<QGraphicsLineItem *>(item)) {
            if (line->data(1).toString() == edgeId) {
                return line;
            }
        }
    }
    return nullptr;
}

QGraphicsPathItem *portDragPreviewItem(QGraphicsScene *scene)
{
    for (QGraphicsItem *item : scene->items()) {
        if (auto *path = dynamic_cast<QGraphicsPathItem *>(item)) {
            if (path->data(1).toString() == QStringLiteral("v2PortDragPreview")) {
                return path;
            }
        }
    }
    return nullptr;
}

void sendHeldMouseMove(QGraphicsView *view, const QPoint &pos, Qt::MouseButton held,
                       Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent move(QEvent::MouseMove, QPointF(pos), QPointF(view->viewport()->mapToGlobal(pos)),
                     Qt::NoButton, held, modifiers);
    QApplication::sendEvent(view->viewport(), &move);
}

bool pointsNear(const QPointF &a, const QPointF &b, qreal eps = 2.0)
{
    return std::fabs(a.x() - b.x()) <= eps && std::fabs(a.y() - b.y()) <= eps;
}

class PopupMenuDriver
{
public:
    PopupMenuDriver(const QString &actionObjectName, bool &triggered)
        : m_targetName(actionObjectName)
        , m_triggered(triggered)
    {
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu || m_done) {
                return;
            }
            m_done = true;
            m_timer.stop();
            for (QAction *act : menu->actions()) {
                if (act->objectName() == m_targetName && act->isEnabled()) {
                    m_triggered = true;
                    menu->setActiveAction(act);
                    QTest::keyClick(menu, Qt::Key_Return);
                    return;
                }
            }
            menu->close();
        });
        m_timer.start();
        m_deadline.setSingleShot(true);
        QObject::connect(&m_deadline, &QTimer::timeout, [this] {
            m_timer.stop();
            while (QWidget *popup = QApplication::activePopupWidget()) {
                popup->close();
            }
        });
        m_deadline.start(2000);
    }

private:
    QString m_targetName;
    bool &m_triggered;
    bool m_done = false;
    QTimer m_timer;
    QTimer m_deadline;
};

class ConfirmDialogDriver
{
public:
    ConfirmDialogDriver(bool accept, QString &capturedObjectName, QString &capturedInfo)
        : m_accept(accept)
        , m_objectName(capturedObjectName)
        , m_info(capturedInfo)
    {
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box || m_done) {
                return;
            }
            m_done = true;
            m_timer.stop();
            m_objectName = box->objectName();
            m_info = box->text() + QLatin1Char('\n') + box->informativeText();
            if (m_accept) {
                if (auto *confirmBtn = box->findChild<QPushButton *>(QStringLiteral("v2ConfirmDeleteButton"))) {
                    confirmBtn->click();
                    return;
                }
            }
            box->reject();
        });
        m_timer.start();
        m_deadline.setSingleShot(true);
        QObject::connect(&m_deadline, &QTimer::timeout, [this] {
            m_timer.stop();
            while (QWidget *modal = QApplication::activeModalWidget()) {
                if (auto *dlg = qobject_cast<QDialog *>(modal)) {
                    dlg->reject();
                } else {
                    modal->close();
                }
            }
        });
        m_deadline.start(2000);
    }

private:
    bool m_accept = false;
    QString &m_objectName;
    QString &m_info;
    bool m_done = false;
    QTimer m_timer;
    QTimer m_deadline;
};

int countLeafItems(QTreeWidget *tree)
{
    int count = 0;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *top = tree->topLevelItem(i);
        for (int j = 0; j < top->childCount(); ++j) {
            if (!top->child(j)->data(0, Qt::UserRole).toString().isEmpty()) {
                ++count;
            }
        }
    }
    return count;
}

QTreeWidgetItem *findLeafByTypeId(QTreeWidget *tree, const QString &typeId)
{
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *top = tree->topLevelItem(i);
        for (int j = 0; j < top->childCount(); ++j) {
            QTreeWidgetItem *leaf = top->child(j);
            if (leaf->data(0, Qt::UserRole).toString() == typeId) {
                return leaf;
            }
        }
    }
    return nullptr;
}

} // namespace

class BlueprintV2CanvasTest final : public QObject
{
    Q_OBJECT

private slots:
    void trustedCatalogAndRejectedBatchLeaveCanvasReadyForRetry()
    {
#ifndef V2_READER_ENTRY
        QSKIP("Reader unavailable");
#else
        QFile bundle(V2_EDITOR_TRUST_FILE);
        QVERIFY(bundle.open(QIODevice::ReadOnly));
        const auto registry = QJsonDocument::fromJson(bundle.readAll()).object();
        BlueprintV2Reader reader;
        reader.setConfiguration(V2_NODE_EXECUTABLE, V2_READER_ENTRY);
        QSignalSpy done(&reader, &BlueprintV2Reader::finished);
        reader.catalog(registry);
        QVERIFY(done.wait(20000));
        const auto catalog = done.takeFirst().first().toJsonObject()["result"].toObject()["nodes"].toArray();
        QCOMPARE(catalog.size(), 4);
        QTemporaryDir project;
        QVERIFY(project.isValid());
        reader.createProject(project.path(), "canvas", "Canvas", "org.blueprint.qt/widgets", registry);
        QVERIFY(done.wait(20000));
        const auto initial = done.takeFirst().first().toJsonObject()["readResult"].toObject();
        const auto source = initial["sourceText"].toString();
        QVERIFY(!source.isEmpty());
        BlueprintV2View view;
        view.openDocument(initial);
        view.setEditorCatalog(catalog, "main");
        view.setEditorState(true, false, false, {});
        auto *tree = view.findChild<QTreeWidget *>("v2NodeLibraryTree");
        auto *add = view.findChild<QPushButton *>("v2AddNodeButton");
        QVERIFY(tree && add);
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        for (const auto &type : {"org.blueprint.qt/start", "org.blueprint.qt/ui-page"}) {
            auto *leaf = findLeafByTypeId(tree, type);
            QVERIFY(leaf);
            tree->setCurrentItem(leaf);
            add->click();
        }
        QCOMPARE(requests.size(), 2);
        QJsonArray batch{requests.takeFirst().first().toJsonArray().first().toObject(),
                         requests.takeFirst().first().toJsonArray().first().toObject()};
        reader.preview(source, batch, registry);
        QVERIFY(done.wait(20000));
        const auto accepted = done.takeFirst().first().toJsonObject()["readResult"].toObject();
        view.setReply(accepted);
        const auto positions = view.exportLayout().positions;
        QVERIFY(positions.contains("start") && positions.contains("ui-page"));

        tree->setCurrentItem(findLeafByTypeId(tree, "org.blueprint.qt/start"));
        add->click();
        QCOMPARE(requests.size(), 1);
        const auto next = requests.takeFirst().first().toJsonArray().first().toObject();
        QCOMPARE(next["nodeId"].toString(), QStringLiteral("start-2"));
        batch.append(next);
        batch.append(BlueprintV2CanvasHelpers::makeAddEdgeEdit(
            "edge-1", "start", "flow-out", "ui-page", "message-in"));
        view.setEditorState(false, false, false, {});
        reader.preview(source, batch, registry);
        add->click();
        QVERIFY(requests.isEmpty());
        QVERIFY(done.wait(20000));
        const auto rejected = done.takeFirst().first().toJsonObject();
        QCOMPARE(rejected["result"].toObject()["status"].toString(), QStringLiteral("failed"));
        QVERIFY(!rejected.contains("readResult"));
        QVERIFY(QJsonDocument(rejected).toJson().contains("EDGE_KIND"));
        const auto error = rejected["result"].toObject()["code"].toString();
        QVERIFY(!error.isEmpty());
        view.setEditorState(true, true, false, error);
        QCOMPARE(view.exportLayout().positions, positions);
        // A second rejection may have the exact same diagnostic.
        add->click();
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.takeFirst().first().toJsonArray().first().toObject(), next);
        view.setEditorState(false, false, false, error);
        view.setEditorState(true, true, false, error);
        add->click();
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.first().first().toJsonArray().first().toObject(), next);
        // The busy notification still carries the previous attempt's error.
        view.setEditorState(false, false, false, error);
        batch.replace(batch.size() - 1, BlueprintV2CanvasHelpers::makeAddEdgeEdit(
            "edge-1", "start", "flow-out", "ui-page", "flow-in"));
        reader.preview(source, batch, registry);
        QVERIFY(done.wait(20000));
        const auto retried = done.takeFirst().first().toJsonObject();
        QCOMPARE(retried["result"].toObject()["status"].toString(), QStringLiteral("prepared"));
        view.setReply(retried["readResult"].toObject());
        view.setEditorState(true, true, false, {});
        QCOMPARE(view.selectedSourceIndex(), 2);
        QVERIFY(view.exportLayout().positions.contains("start-2"));
#endif
    }

    void helpersCatalogFilterIdAndOrderedDeletePlan()
    {
        const auto parsed = BlueprintV2CanvasHelpers::parseCatalogNodes(makeSampleCatalog());
        QCOMPARE(parsed.size(), 4);
        QCOMPARE(BlueprintV2CanvasHelpers::catalogCategories(parsed),
                 QStringList({QStringLiteral("Flow"), QStringLiteral("Logic"), QStringLiteral("UI")}));

        const auto flowOnly = BlueprintV2CanvasHelpers::filterCatalogNodes(parsed, QStringLiteral("Flow"), {});
        QCOMPARE(flowOnly.size(), 2);

        const auto searchLogic = BlueprintV2CanvasHelpers::filterCatalogNodes(parsed, {}, QStringLiteral("logic-module"));
        QCOMPARE(searchLogic.size(), 1);
        QCOMPARE(searchLogic.constFirst().typeId, QStringLiteral("org.blueprint.qt/logic-module"));

        QCOMPARE(BlueprintV2CanvasHelpers::normalizeNodeIdBase(QStringLiteral("org.blueprint.qt/logic-module")),
                 QStringLiteral("logic-module"));
        QCOMPARE(BlueprintV2CanvasHelpers::normalizeNodeIdBase(QStringLiteral("org.example/My_Node.v1@2")),
                 QStringLiteral("my-node-v1"));
        QCOMPARE(BlueprintV2CanvasHelpers::normalizeNodeIdBase(QStringLiteral("///")),
                 QStringLiteral("node"));

        QSet<QString> existingNodes;
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextNodeId(QStringLiteral("org.blueprint.qt/logic-module"), existingNodes),
                 QStringLiteral("logic-module"));
        existingNodes.insert(QStringLiteral("logic-module"));
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextNodeId(QStringLiteral("org.blueprint.qt/logic-module"), existingNodes),
                 QStringLiteral("logic-module-2"));
        existingNodes.insert(QStringLiteral("logic-module-2"));
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextNodeId(QStringLiteral("org.blueprint.qt/logic-module"), existingNodes),
                 QStringLiteral("logic-module-3"));

        QSet<QString> existingEdges{QStringLiteral("edge-1")};
        QCOMPARE(BlueprintV2CanvasHelpers::generateNextEdgeId(existingEdges), QStringLiteral("edge-2"));

        // Multi-delete ordered replay: deleting compute (index 1) and result (index 2)
        // must list exact current incident edges at each step (shared edges removed only at step 1).
        const QJsonObject sample = makeSampleReadResult();
        const BlueprintV2DeletePlan plan = BlueprintV2CanvasHelpers::buildDeletePlan(
            sample, {1, 2}, {QStringLiteral("e-compute-result")});
        QCOMPARE(plan.deletedNodeIds, QStringList({QStringLiteral("compute"), QStringLiteral("result")}));
        QCOMPARE(plan.incidentEdges.size(), 3);
        QCOMPARE(plan.edits.size(), 2);

        const QJsonObject step0 = plan.edits.at(0).toObject();
        QCOMPARE(step0.value(QStringLiteral("kind")).toString(), QStringLiteral("remove-node"));
        QCOMPARE(step0.value(QStringLiteral("nodeId")).toString(), QStringLiteral("compute"));
        QCOMPARE(step0.value(QStringLiteral("edgeIds")).toArray(),
                 QJsonArray({QStringLiteral("e-start-compute"), QStringLiteral("e-compute-result"), QStringLiteral("e-msg")}));

        const QJsonObject step1 = plan.edits.at(1).toObject();
        QCOMPARE(step1.value(QStringLiteral("kind")).toString(), QStringLiteral("remove-node"));
        QCOMPARE(step1.value(QStringLiteral("nodeId")).toString(), QStringLiteral("result"));
        // All edges incident to result were already removed with compute at step 0!
        QCOMPARE(step1.value(QStringLiteral("edgeIds")).toArray(), QJsonArray{});
    }

    void nodeLibraryCategorySearchAndCreateAtPosition()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject initial = makeSampleReadResult();
        view.openDocument(initial);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        auto *panel = view.findChild<QWidget *>(QStringLiteral("v2NodeLibraryPanel"));
        auto *category = view.findChild<QComboBox *>(QStringLiteral("v2NodeLibraryCategoryCombo"));
        auto *search = view.findChild<QLineEdit *>(QStringLiteral("v2NodeLibrarySearchEdit"));
        auto *tree = view.findChild<QTreeWidget *>(QStringLiteral("v2NodeLibraryTree"));
        auto *addButton = view.findChild<QPushButton *>(QStringLiteral("v2AddNodeButton"));
        QVERIFY(panel && panel->isVisible());
        QVERIFY(category && search && tree && addButton);
        QCOMPARE(countLeafItems(tree), 4);

        // Filter by category.
        const int flowIdx = category->findData(QStringLiteral("Flow"));
        QVERIFY(flowIdx > 0);
        category->setCurrentIndex(flowIdx);
        QCOMPARE(countLeafItems(tree), 2);

        // Filter by search within category.
        search->setText(QStringLiteral("end"));
        QCOMPARE(countLeafItems(tree), 1);
        QVERIFY(findLeafByTypeId(tree, QStringLiteral("org.blueprint.qt/end")) != nullptr);

        // Clear filters.
        category->setCurrentIndex(0);
        search->clear();
        QCOMPARE(countLeafItems(tree), 4);

        // Select a node type and click Add to Canvas twice rapidly before setReply:
        // verifies normalized base ID + pending ID reservation (no duplicate IDs in flight).
        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);
        QTreeWidgetItem *logicLeaf = findLeafByTypeId(tree, QStringLiteral("org.blueprint.qt/logic-module"));
        QVERIFY(logicLeaf);
        tree->setCurrentItem(logicLeaf);
        QVERIFY(addButton->isEnabled());
        addButton->click();
        addButton->click();
        QCOMPARE(topoSpy.size(), 2);
        const QJsonArray addEdits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(addEdits.size(), 1);
        const QJsonObject addObj = addEdits.at(0).toObject();
        QCOMPARE(addObj.value(QStringLiteral("kind")).toString(), QStringLiteral("add-node"));
        QCOMPARE(addObj.value(QStringLiteral("typeId")).toString(), QStringLiteral("org.blueprint.qt/logic-module"));
        QCOMPARE(addObj.value(QStringLiteral("unitId")).toString(), QStringLiteral("main"));
        QCOMPARE(addObj.value(QStringLiteral("nodeId")).toString(), QStringLiteral("logic-module"));
        const QJsonObject addObj2 = topoSpy.at(1).at(0).toJsonArray().at(0).toObject();
        QCOMPARE(addObj2.value(QStringLiteral("nodeId")).toString(), QStringLiteral("logic-module-2"));

        // Non-empty editor error clears pending reservations cleanly.
        view.setEditorState(true, false, false, QStringLiteral("Preview rejected"));
        view.setEditorState(true, false, false, {});

        // Drag-and-drop at an exact canvas position with grid snap enabled, then verify layout placement.
        view.setGridSnapEnabled(true);
        QGraphicsView *gv = view.graphicsView();
        const QPoint dropVpPos(gv->viewport()->width() / 2 + 53, gv->viewport()->height() / 2 - 37);
        const QPointF rawDropScene = gv->mapToScene(dropVpPos);
        const QPointF expectedSnapped(
            std::round(rawDropScene.x() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep,
            std::round(rawDropScene.y() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep);

        QMimeData mime;
        mime.setData(QString::fromLatin1(BlueprintV2CanvasHelpers::NodeTypeMimeType),
                     QByteArray("org.blueprint.qt/ui-page"));
        QDragEnterEvent dragEnter(dropVpPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(gv->viewport(), &dragEnter);
        QVERIFY(dragEnter.isAccepted());

        QSignalSpy layoutSpy(&view, &BlueprintV2View::layoutChanged);
        QDropEvent dropEvent(QPointF(dropVpPos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(gv->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QCOMPARE(topoSpy.size(), 3);

        const QJsonObject droppedEdit = topoSpy.at(2).at(0).toJsonArray().at(0).toObject();
        const QString createdNodeId = droppedEdit.value(QStringLiteral("nodeId")).toString();
        QCOMPARE(droppedEdit.value(QStringLiteral("kind")).toString(), QStringLiteral("add-node"));
        QCOMPARE(droppedEdit.value(QStringLiteral("typeId")).toString(), QStringLiteral("org.blueprint.qt/ui-page"));
        QCOMPARE(createdNodeId, QStringLiteral("ui-page"));

        // Simulate Core accepting the preview and returning updated readResult with the new node appended.
        QJsonArray updatedNodes = initial.value(QStringLiteral("document")).toObject().value(QStringLiteral("nodes")).toArray();
        updatedNodes.append(makeNodeData(createdNodeId, QStringLiteral("main"), QStringLiteral("org.blueprint.qt/ui-page"), {}));
        const QJsonObject updatedReply = makeReadResult(
            updatedNodes,
            initial.value(QStringLiteral("document")).toObject().value(QStringLiteral("edges")).toArray());
        view.setReply(updatedReply);
        QCoreApplication::processEvents();

        const int newIndex = updatedNodes.size() - 1;
        QVERIFY2(pointsNear(view.nodePosition(newIndex), expectedSnapped, 0.5),
                 qPrintable(QStringLiteral("placed (%1,%2) vs expected (%3,%4)")
                                .arg(view.nodePosition(newIndex).x()).arg(view.nodePosition(newIndex).y())
                                .arg(expectedSnapped.x()).arg(expectedSnapped.y())));
        QCOMPARE(view.selectedSourceIndex(), newIndex);
        QVERIFY(view.exportLayout().positions.contains(createdNodeId));
        QVERIFY(pointsNear(view.exportLayout().positions.value(createdNodeId), expectedSnapped, 0.5));
        QVERIFY(layoutSpy.size() >= 1);

        // Verify context menu "Add Node" submenu on empty canvas creates at exact right-click scenePos.
        const QPoint emptyVp(18, 18);
        const QPointF emptyScene = gv->mapToScene(emptyVp);
        const QPointF expectedCtxSnapped(
            std::round(emptyScene.x() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep,
            std::round(emptyScene.y() / BlueprintV2View::GridStep) * BlueprintV2View::GridStep);
        bool addMenuTriggered = false;
        {
            QTimer menuTimer;
            QTimer deadlineTimer;
            menuTimer.setInterval(10);
            deadlineTimer.setSingleShot(true);
            bool done = false;
            QObject::connect(&menuTimer, &QTimer::timeout, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu || done) {
                    return;
                }
                done = true;
                menuTimer.stop();
                for (QAction *act : menu->actions()) {
                    if (act->menu() && act->menu()->objectName() == QStringLiteral("v2AddNodeMenu")) {
                        QMenu *addMenu = act->menu();
                        // Categories submenu -> pick first leaf action.
                        for (QAction *catAct : addMenu->actions()) {
                            QMenu *sub = catAct->menu();
                            if (sub && !sub->actions().isEmpty()) {
                                addMenuTriggered = true;
                                QAction *leaf = sub->actions().constFirst();
                                menu->setActiveAction(act);
                                addMenu->popup(menu->pos());
                                addMenu->setActiveAction(catAct);
                                sub->popup(addMenu->pos());
                                sub->setActiveAction(leaf);
                                QTest::keyClick(sub, Qt::Key_Return);
                                return;
                            }
                        }
                    }
                }
                menu->close();
            });
            QObject::connect(&deadlineTimer, &QTimer::timeout, [&] {
                menuTimer.stop();
                while (QWidget *popup = QApplication::activePopupWidget()) {
                    popup->close();
                }
            });
            menuTimer.start();
            deadlineTimer.start(2000);
            QContextMenuEvent emptyCtx(QContextMenuEvent::Mouse, emptyVp, gv->viewport()->mapToGlobal(emptyVp));
            QApplication::sendEvent(gv->viewport(), &emptyCtx);
        }
        QVERIFY(addMenuTriggered);
        QCOMPARE(topoSpy.size(), 4);
        const QJsonObject ctxAddEdit = topoSpy.at(3).at(0).toJsonArray().at(0).toObject();
        const QString ctxCreatedId = ctxAddEdit.value(QStringLiteral("nodeId")).toString();
        QCOMPARE(ctxAddEdit.value(QStringLiteral("kind")).toString(), QStringLiteral("add-node"));
        QJsonArray ctxNodes = updatedNodes;
        ctxNodes.append(makeNodeData(ctxCreatedId, QStringLiteral("main"),
                                     ctxAddEdit.value(QStringLiteral("typeId")).toString(), {}));
        view.setReply(makeReadResult(
            ctxNodes,
            initial.value(QStringLiteral("document")).toObject().value(QStringLiteral("edges")).toArray()));
        QCoreApplication::processEvents();
        QVERIFY(pointsNear(view.nodePosition(ctxNodes.size() - 1), expectedCtxSnapped, 0.5));

        // Read-only gating: disabling editor prevents add/drop emissions.
        view.setEditorState(false, false, false, {});
        QVERIFY(!addButton->isEnabled());
        QDropEvent blockedDrop(QPointF(dropVpPos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(gv->viewport(), &blockedDrop);
        QVERIFY(!blockedDrop.isAccepted());
        QCOMPARE(topoSpy.size(), 4);
    }

    void outputToInputPortDragVisualFeedbackAndNoQtSemantics()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject sample = makeSampleReadResult();
        BlueprintV2Layout layout;
        layout.positions.insert(QStringLiteral("start"), QPointF(0.0, 0.0));
        layout.positions.insert(QStringLiteral("compute"), QPointF(420.0, 260.0));
        layout.positions.insert(QStringLiteral("result"), QPointF(420.0, 0.0));
        layout.positions.insert(QStringLiteral("isolated"), QPointF(0.0, 260.0));
        layout.center = QPointF(380.0, 180.0);
        layout.zoom = 0.75;
        view.openDocument(sample, &layout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        QGraphicsView *gv = view.graphicsView();
        QGraphicsRectItem *startNode = nodeItemForIndex(gv->scene(), 0);
        QGraphicsRectItem *resultNode = nodeItemForIndex(gv->scene(), 2);
        QVERIFY(startNode && resultNode);

        // Port positions: start has 1 out port at (width, 118); result has 2 in ports:
        // port 0 (control flow-in) at (0, 118), port 1 (data msg-in) at (0, 158).
        // Connecting start.flow-out (control) -> result.msg-in (data) proves Qt performs NO semantic validation!
        const QPointF outScene = startNode->mapToScene(QPointF(startNode->rect().width(), 118.0));
        const QPointF inScene = resultNode->mapToScene(QPointF(0.0, 158.0));
        const QPoint outVp = gv->mapFromScene(outScene);
        const QPoint midVp = gv->mapFromScene((outScene + inScene) * 0.5);
        const QPoint inVp = gv->mapFromScene(inScene);
        QVERIFY(gv->viewport()->rect().contains(outVp));
        QVERIFY(gv->viewport()->rect().contains(inVp));

        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);

        // Press on output port -> preview curve appears.
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        QGraphicsPathItem *preview = portDragPreviewItem(gv->scene());
        QVERIFY2(preview != nullptr, "dragging from output port must show a visual preview curve");
        QVERIFY(!preview->data(0).isValid());
        QCOMPARE(preview->pen().style(), Qt::DashLine);

        // Move through empty space -> still dashed.
        sendHeldMouseMove(gv, midVp, Qt::LeftButton);
        QVERIFY(portDragPreviewItem(gv->scene()) != nullptr);
        QCOMPARE(preview->pen().style(), Qt::DashLine);

        // Hover over target input port -> neutral target-snap focus (solid accent, NOT portCompatible green).
        sendHeldMouseMove(gv, inVp, Qt::LeftButton);
        QCOMPARE(preview->pen().style(), Qt::SolidLine);
        QCOMPARE(preview->pen().color(), EditorTheme::colors().accent);
        QVERIFY(preview->pen().color() != EditorTheme::colors().portCompatible);

        // Release on input port -> emits exact add-edge edit and cleans up preview.
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QVERIFY(portDragPreviewItem(gv->scene()) == nullptr);
        QCOMPARE(topoSpy.size(), 1);

        const QJsonArray edits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(edits.size(), 1);
        const QJsonObject edgeEdit = edits.at(0).toObject();
        QCOMPARE(edgeEdit.value(QStringLiteral("kind")).toString(), QStringLiteral("add-edge"));
        QCOMPARE(edgeEdit.value(QStringLiteral("edgeId")).toString(), QStringLiteral("edge-1"));
        QCOMPARE(edgeEdit.value(QStringLiteral("from")).toObject().value(QStringLiteral("nodeId")).toString(),
                 QStringLiteral("start"));
        QCOMPARE(edgeEdit.value(QStringLiteral("from")).toObject().value(QStringLiteral("portId")).toString(),
                 QStringLiteral("flow-out"));
        QCOMPARE(edgeEdit.value(QStringLiteral("to")).toObject().value(QStringLiteral("nodeId")).toString(),
                 QStringLiteral("result"));
        QCOMPARE(edgeEdit.value(QStringLiteral("to")).toObject().value(QStringLiteral("portId")).toString(),
                 QStringLiteral("msg-in"));

        // Rapid second drag before setReply reserves pending edge IDs -> edge-2.
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        sendHeldMouseMove(gv, inVp, Qt::LeftButton);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QCOMPARE(topoSpy.size(), 2);
        QCOMPARE(topoSpy.at(1).at(0).toJsonArray().at(0).toObject().value(QStringLiteral("edgeId")).toString(),
                 QStringLiteral("edge-2"));

        // Escape cancels an active port drag without emitting.
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        QVERIFY(portDragPreviewItem(gv->scene()) != nullptr);
        QTest::keyClick(gv, Qt::Key_Escape);
        QVERIFY(portDragPreviewItem(gv->scene()) == nullptr);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QCOMPARE(topoSpy.size(), 2);

        // Pressing an input port must NOT start an edge drag (output -> input only).
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::NoModifier, inVp);
        QVERIFY(portDragPreviewItem(gv->scene()) == nullptr);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::NoModifier, outVp);
        QCOMPARE(topoSpy.size(), 2);
    }

    void edgeSelectionAndDeletionAndChannelsNonDeletable()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        QJsonObject sample = makeSampleReadResult();
        BlueprintV2Layout layout;
        layout.positions.insert(QStringLiteral("start"), QPointF(0.0, 0.0));
        layout.positions.insert(QStringLiteral("compute"), QPointF(480.0, 0.0));
        layout.positions.insert(QStringLiteral("result"), QPointF(960.0, 0.0));
        layout.positions.insert(QStringLiteral("isolated"), QPointF(480.0, 320.0));
        layout.center = QPointF(480.0, 120.0);
        layout.zoom = 1.0;
        view.openDocument(sample, &layout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        QGraphicsView *gv = view.graphicsView();
        QGraphicsLineItem *edge = edgeItemForId(gv->scene(), QStringLiteral("e-start-compute"));
        QVERIFY(edge);
        QVERIFY(!edge->data(0).isValid());

        const QPoint edgeMidVp = gv->mapFromScene(edge->line().center());
        QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, edgeMidVp);
        QCOMPARE(view.selectedEdgeIds(), QStringList{QStringLiteral("e-start-compute")});
        QVERIFY(view.selectedSourceIndices().isEmpty());
        QVERIFY(view.findChild<QPlainTextEdit *>(QStringLiteral("v2Properties"))
                    ->toPlainText()
                    .contains(QStringLiteral("e-start-compute")));

        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);
        gv->setFocus();
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topoSpy.size(), 1);
        const QJsonArray edits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(edits.size(), 1);
        QCOMPARE(edits.at(0).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("remove-edge"));
        // Context menu Delete Edge on an edge item.
        bool deleteEdgeMenuClicked = false;
        {
            PopupMenuDriver menuDriver(QStringLiteral("v2DeleteSelectionAction"), deleteEdgeMenuClicked);
            QContextMenuEvent edgeCtx(QContextMenuEvent::Mouse, edgeMidVp, gv->viewport()->mapToGlobal(edgeMidVp));
            QApplication::sendEvent(gv->viewport(), &edgeCtx);
        }
        QVERIFY(deleteEdgeMenuClicked);
        QCOMPARE(topoSpy.size(), 2);
        QCOMPARE(topoSpy.at(1).at(0).toJsonArray().at(0).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("remove-edge"));
        QCOMPARE(topoSpy.at(1).at(0).toJsonArray().at(0).toObject().value(QStringLiteral("edgeId")).toString(),
                 QStringLiteral("e-start-compute"));

        // Declared channel items are metadata-only: non-selectable and non-deletable.
        QJsonObject withChannel = makeReadResult(
            sample.value(QStringLiteral("document")).toObject().value(QStringLiteral("nodes")).toArray(),
            QJsonArray{},
            QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("chan-meta")},
                    {QStringLiteral("source"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("start")},
                                                           {QStringLiteral("portId"), QStringLiteral("flow-out")}}},
                    {QStringLiteral("target"), QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("compute")},
                                                           {QStringLiteral("portId"), QStringLiteral("flow-in")}}},
                },
            });
        view.openDocument(withChannel, &layout);
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();
        QGraphicsLineItem *channelLine = nullptr;
        for (QGraphicsItem *item : gv->scene()->items()) {
            if (auto *line = dynamic_cast<QGraphicsLineItem *>(item)) {
                channelLine = line;
                break;
            }
        }
        QVERIFY(channelLine != nullptr);
        QVERIFY(!(channelLine->flags() & QGraphicsItem::ItemIsSelectable));
        QVERIFY(!channelLine->data(0).isValid());
        QVERIFY(!channelLine->data(1).isValid());
        const QPoint chanMidVp = gv->mapFromScene(channelLine->line().center());
        QTest::mouseClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, chanMidVp);
        QVERIFY(view.selectedEdgeIds().isEmpty());
        gv->setFocus();
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topoSpy.size(), 2);
    }

    void marqueeMultiDeleteWithExplicitIncidentEdgeConfirmation()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject sample = makeSampleReadResult();
        BlueprintV2Layout layout;
        layout.positions.insert(QStringLiteral("start"), QPointF(0.0, 0.0));
        layout.positions.insert(QStringLiteral("compute"), QPointF(420.0, 0.0));
        layout.positions.insert(QStringLiteral("result"), QPointF(840.0, 0.0));
        layout.positions.insert(QStringLiteral("isolated"), QPointF(0.0, 380.0));
        layout.center = QPointF(500.0, 180.0);
        layout.zoom = 0.8;
        view.openDocument(sample, &layout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        QGraphicsView *gv = view.graphicsView();
        QGraphicsRectItem *computeNode = nodeItemForIndex(gv->scene(), 1);
        QGraphicsRectItem *resultNode = nodeItemForIndex(gv->scene(), 2);
        QGraphicsRectItem *isolatedNode = nodeItemForIndex(gv->scene(), 3);
        QVERIFY(computeNode && resultNode && isolatedNode);

        // Marquee-select compute & result with Ctrl + Left Drag.
        const QRectF band = computeNode->sceneBoundingRect().united(resultNode->sceneBoundingRect());
        const QPoint startVp = gv->mapFromScene(band.topLeft() - QPointF(24.0, 24.0));
        const QPoint endVp = gv->mapFromScene(band.bottomRight() + QPointF(24.0, 24.0));
        gv->scene()->clearSelection();
        QTest::mousePress(gv->viewport(), Qt::LeftButton, Qt::ControlModifier, startVp);
        sendHeldMouseMove(gv, endVp, Qt::LeftButton, Qt::ControlModifier);
        QTest::mouseRelease(gv->viewport(), Qt::LeftButton, Qt::ControlModifier, endVp);
        QCOMPARE(view.selectedSourceIndices(), QVector<int>({1, 2}));

        QSignalSpy topoSpy(&view, &BlueprintV2View::topologyRequested);
        gv->setFocus();

        // First attempt: user cancels the explicit incident-edge confirmation -> nothing emitted.
        QString dialogObjName;
        QString dialogInfoText;
        {
            ConfirmDialogDriver cancelDriver(false, dialogObjName, dialogInfoText);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(dialogObjName, QStringLiteral("v2DeleteIncidentEdgesDialog"));
        QVERIFY(dialogInfoText.contains(QStringLiteral("e-start-compute")));
        QVERIFY(dialogInfoText.contains(QStringLiteral("e-compute-result")));
        QVERIFY(dialogInfoText.contains(QStringLiteral("e-msg")));
        QCOMPARE(topoSpy.size(), 0);

        // Second attempt: user confirms -> exact ordered remove-node edits emitted.
        QString confirmObjName;
        QString confirmInfoText;
        {
            ConfirmDialogDriver acceptDriver(true, confirmObjName, confirmInfoText);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(confirmObjName, QStringLiteral("v2DeleteIncidentEdgesDialog"));
        QCOMPARE(topoSpy.size(), 1);
        const QJsonArray edits = topoSpy.at(0).at(0).toJsonArray();
        QCOMPARE(edits.size(), 2);
        QCOMPARE(edits.at(0).toObject().value(QStringLiteral("nodeId")).toString(), QStringLiteral("compute"));
        QCOMPARE(edits.at(0).toObject().value(QStringLiteral("edgeIds")).toArray().size(), 3);
        QCOMPARE(edits.at(1).toObject().value(QStringLiteral("nodeId")).toString(), QStringLiteral("result"));
        QCOMPARE(edits.at(1).toObject().value(QStringLiteral("edgeIds")).toArray().size(), 0);

        // Deleting an isolated node (0 incident edges) needs no confirmation dialog.
        gv->scene()->clearSelection();
        isolatedNode->setSelected(true);
        QTest::keyClick(gv, Qt::Key_Delete);
        QCOMPARE(topoSpy.size(), 2);
        const QJsonArray isolatedEdits = topoSpy.at(1).at(0).toJsonArray();
        QCOMPARE(isolatedEdits.size(), 1);
        QCOMPARE(isolatedEdits.at(0).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("remove-node"));
        QCOMPARE(isolatedEdits.at(0).toObject().value(QStringLiteral("nodeId")).toString(), QStringLiteral("isolated"));
        QCOMPARE(isolatedEdits.at(0).toObject().value(QStringLiteral("edgeIds")).toArray(), QJsonArray{});
    }

    void mixedDeletionConfirmsExactlyTheRequestedEdges()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        view.openDocument(makeSampleReadResult());
        view.setEditorState(true, false, false, {});
        QCoreApplication::processEvents();

        auto *gv = view.graphicsView();
        auto *start = nodeItemForIndex(gv->scene(), 0);
        auto *isolated = nodeItemForIndex(gv->scene(), 3);
        auto *connected = edgeItemForId(gv->scene(), "e-start-compute");
        auto *separate = edgeItemForId(gv->scene(), "e-compute-result");
        QVERIFY(start && isolated && connected && separate);
        gv->scene()->clearSelection();
        start->setSelected(true);
        connected->setSelected(true); // Already removed with the selected node.
        separate->setSelected(true);
        QSignalSpy requests(&view, &BlueprintV2View::topologyRequested);
        QString name, prompt;
        {
            ConfirmDialogDriver cancel(false, name, prompt);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(name, QStringLiteral("v2DeleteIncidentEdgesDialog"));
        QVERIFY(prompt.contains("selected nodes (1) and all listed edges (2)"));
        QVERIFY(prompt.contains("Connected to selected nodes (1)\n• e-start-compute (start.flow-out → compute.flow-in)"));
        QVERIFY(prompt.contains("Selected separately (1)\n• e-compute-result (compute.flow-out → result.flow-in)"));
        QCOMPARE(prompt.count("e-start-compute"), 1);
        QCOMPARE(prompt.count("e-compute-result"), 1);
        QVERIFY(!prompt.contains("e-msg"));
        QVERIFY(requests.isEmpty());

        QString confirmed;
        {
            ConfirmDialogDriver accept(true, name, confirmed);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QCOMPARE(confirmed, prompt);
        QCOMPARE(requests.size(), 1);
        const auto removeSeparate = BlueprintV2CanvasHelpers::makeRemoveEdgeEdit("e-compute-result");
        const QJsonArray expected{
            removeSeparate, BlueprintV2CanvasHelpers::makeRemoveNodeEdit("start", {"e-start-compute"})};
        QCOMPARE(requests.takeFirst().first().toJsonArray(), expected);

        // A node without incident edges still needs confirmation when another edge is selected.
        gv->scene()->clearSelection();
        isolated->setSelected(true);
        separate->setSelected(true);
        prompt.clear();
        {
            ConfirmDialogDriver accept(true, name, prompt);
            QTest::keyClick(gv, Qt::Key_Delete);
        }
        QVERIFY(prompt.contains("selected nodes (1) and all listed edges (1)"));
        QVERIFY(prompt.contains("Selected separately (1)\n• e-compute-result"));
        QVERIFY(!prompt.contains("e-start-compute"));
        QCOMPARE(requests.size(), 1);
        const QJsonArray isolatedExpected{
            removeSeparate, BlueprintV2CanvasHelpers::makeRemoveNodeEdit("isolated", {})};
        QCOMPARE(requests.takeFirst().first().toJsonArray(), isolatedExpected);
    }

    void spacePanRestoresCursorOnReleaseAndFocusLoss()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        view.openDocument(makeSampleReadResult());
        auto *gv = view.graphicsView();
        auto *viewport = gv->viewport();
        gv->setFocus();
        QTRY_VERIFY(gv->hasFocus());
        const auto idle = viewport->cursor().shape();
        QTest::keyPress(gv, Qt::Key_Space);
        QCOMPARE(viewport->cursor().shape(), Qt::OpenHandCursor);
        gv->clearFocus();
        QVERIFY(!gv->hasFocus());
        QCOMPARE(viewport->cursor().shape(), idle);
        QTest::keyRelease(gv, Qt::Key_Space);

        gv->setFocus();
        QTest::keyPress(gv, Qt::Key_Space);
        const QPoint start = viewport->rect().center();
        const QPoint end = start + QPoint(QApplication::startDragDistance() + 20, 0);
        QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, start);
        sendHeldMouseMove(gv, end, Qt::LeftButton);
        QCOMPARE(viewport->cursor().shape(), Qt::ClosedHandCursor);
        gv->clearFocus();
        QCOMPARE(viewport->cursor().shape(), idle);
        QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, end);
        QTest::keyRelease(gv, Qt::Key_Space);

        gv->setFocus();
        QTest::keyPress(gv, Qt::Key_Space);
        QCOMPARE(viewport->cursor().shape(), Qt::OpenHandCursor);
        QTest::keyRelease(gv, Qt::Key_Space);
        QCOMPARE(viewport->cursor().shape(), idle);
    }

    void undoRedoShortcutsButtonsContextMenuAndPropertiesSignal()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        view.openDocument(makeSampleReadResult());
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, true, false, QStringLiteral("Sample core diagnostic error"));
        QCoreApplication::processEvents();

        auto *errorLabel = view.findChild<QLabel *>(QStringLiteral("v2EditorError"));
        auto *undoBtn = view.findChild<QPushButton *>(QStringLiteral("v2UndoButton"));
        auto *redoBtn = view.findChild<QPushButton *>(QStringLiteral("v2RedoButton"));
        auto *editPropsBtn = view.findChild<QPushButton *>(QStringLiteral("v2EditPropertiesButton"));
        auto *editValuesBtn = view.findChild<QPushButton *>(QStringLiteral("v2EditValuesButton"));
        QVERIFY(errorLabel && errorLabel->isVisible());
        QCOMPARE(errorLabel->text(), QStringLiteral("Sample core diagnostic error"));
        QVERIFY(undoBtn && undoBtn->isEnabled());
        QVERIFY(redoBtn && !redoBtn->isEnabled());
        QVERIFY(editPropsBtn && editPropsBtn->isEnabled());

        QSignalSpy undoSpy(&view, &BlueprintV2View::undoRequested);
        QSignalSpy redoSpy(&view, &BlueprintV2View::redoRequested);
        QSignalSpy propsSpy(&view, &BlueprintV2View::editPropertiesRequested);
        QSignalSpy legacyEditSpy(&view, &BlueprintV2View::editRequested);

        // Button & shortcut undo.
        undoBtn->click();
        QCOMPARE(undoSpy.size(), 1);

        QGraphicsView *gv = view.graphicsView();
        gv->setFocus();
        QTest::keyClick(gv, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(undoSpy.size(), 2);

        // Redo disabled -> Ctrl+Y / Ctrl+Shift+Z do not emit.
        QTest::keyClick(gv, Qt::Key_Y, Qt::ControlModifier);
        QTest::keyClick(gv, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(redoSpy.size(), 0);

        // Enable redo and clear error.
        view.setEditorState(true, false, true, {});
        QVERIFY(!errorLabel->isVisible());
        QVERIFY(!undoBtn->isEnabled());
        QVERIFY(redoBtn->isEnabled());

        redoBtn->click();
        QTest::keyClick(gv, Qt::Key_Y, Qt::ControlModifier);
        QTest::keyClick(gv, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(redoSpy.size(), 3);

        // Context menu redo on empty canvas.
        bool redoMenuClicked = false;
        {
            PopupMenuDriver menuDriver(QStringLiteral("v2RedoAction"), redoMenuClicked);
            QContextMenuEvent ctxEvent(QContextMenuEvent::Mouse, QPoint(5, 5), gv->viewport()->mapToGlobal(QPoint(5, 5)));
            QApplication::sendEvent(gv->viewport(), &ctxEvent);
        }
        QVERIFY(redoMenuClicked);
        QCOMPARE(redoSpy.size(), 4);

        // Properties via button, double-click, and node context menu (legacy editValuesButton stays separate).
        editPropsBtn->click();
        QCOMPARE(propsSpy.size(), 1);
        QCOMPARE(legacyEditSpy.size(), 0);

        editValuesBtn->click();
        QCOMPARE(legacyEditSpy.size(), 1);
        QCOMPARE(propsSpy.size(), 1);

        QGraphicsRectItem *node0 = nodeItemForIndex(gv->scene(), 0);
        QVERIFY(node0);
        const QPoint node0CenterVp = gv->mapFromScene(node0->sceneBoundingRect().center());
        QTest::mouseDClick(gv->viewport(), Qt::LeftButton, Qt::NoModifier, node0CenterVp);
        QCOMPARE(view.selectedSourceIndex(), 0);
        QCOMPARE(propsSpy.size(), 2);

        bool propsMenuClicked = false;
        {
            PopupMenuDriver menuDriver(QStringLiteral("v2EditPropertiesAction"), propsMenuClicked);
            QContextMenuEvent nodeCtx(QContextMenuEvent::Mouse, node0CenterVp, gv->viewport()->mapToGlobal(node0CenterVp));
            QApplication::sendEvent(gv->viewport(), &nodeCtx);
        }
        QVERIFY(propsMenuClicked);
        QCOMPARE(propsSpy.size(), 3);
    }

    void layoutPersistenceAcrossDeleteUndoAndThemeSwitch()
    {
        BlueprintV2View view;
        view.resize(1200, 760);
        view.show();
        QCoreApplication::processEvents();

        const QJsonObject full = makeSampleReadResult();
        BlueprintV2Layout initialLayout;
        initialLayout.positions.insert(QStringLiteral("start"), QPointF(48.0, 72.0));
        initialLayout.positions.insert(QStringLiteral("compute"), QPointF(480.0, 96.0));
        initialLayout.positions.insert(QStringLiteral("result"), QPointF(912.0, 144.0));
        initialLayout.positions.insert(QStringLiteral("isolated"), QPointF(192.0, 384.0));
        initialLayout.center = QPointF(480.0, 200.0);
        initialLayout.zoom = 1.0;

        view.openDocument(full, &initialLayout);
        view.setEditorCatalog(makeSampleCatalog(), QStringLiteral("main"));
        view.setEditorState(true, true, false, {});
        QCoreApplication::processEvents();

        // Simulate deleting "compute" (index 1): "result" shifts from index 2 -> 1,
        // and MUST stay at (912, 144) instead of jumping to compute's old (480, 96)!
        QJsonArray withoutCompute;
        const QJsonArray allDocNodes = full.value(QStringLiteral("document")).toObject().value(QStringLiteral("nodes")).toArray();
        for (int i = 0; i < allDocNodes.size(); ++i) {
            if (i != 1) {
                withoutCompute.append(allDocNodes.at(i));
            }
        }
        view.setReply(makeReadResult(withoutCompute, QJsonArray{}));
        QCoreApplication::processEvents();

        QVERIFY(pointsNear(view.nodePosition(0), QPointF(48.0, 72.0), 0.5));
        QVERIFY(pointsNear(view.nodePosition(1), QPointF(912.0, 144.0), 0.5));
        QVERIFY(pointsNear(view.nodePosition(2), QPointF(192.0, 384.0), 0.5));
        QVERIFY(!view.exportLayout().positions.contains(QStringLiteral("compute")));

        // Simulate Undo restoring "compute": it must return to its exact previous position (480, 96)!
        view.setReply(full);
        QCoreApplication::processEvents();
        QVERIFY(pointsNear(view.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        QVERIFY(pointsNear(view.nodePosition(2), QPointF(912.0, 144.0), 0.5));

        // Save layout via BlueprintV2LayoutStore and reload in a fresh view.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString blueprintFile = dir.filePath(QStringLiteral("blueprint.json"));
        {
            QFile file(blueprintFile);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{}");
        }
        BlueprintV2LayoutStore store;
        BlueprintV2Layout loaded;
        bool found = false;
        QString error;
        QVERIFY2(store.open(blueprintFile, loaded, found, error), qPrintable(error));
        QVERIFY(!found);
        const BlueprintV2Layout exported = view.exportLayout();
        QVERIFY2(store.save(exported, error), qPrintable(error));

        BlueprintV2LayoutStore reopenStore;
        QVERIFY2(reopenStore.open(blueprintFile, loaded, found, error), qPrintable(error));
        QVERIFY(found);

        BlueprintV2View reopened;
        reopened.resize(1200, 760);
        reopened.show();
        reopened.openDocument(full, &loaded);
        QCoreApplication::processEvents();
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        QVERIFY(pointsNear(reopened.nodePosition(2), QPointF(912.0, 144.0), 0.5));

        // Theme switch (Dark <-> Light) and LanguageChange preserve positions cleanly.
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Dark);
        reopened.refreshPresentation();
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        QEvent langEvent(QEvent::LanguageChange);
        QApplication::sendEvent(&reopened, &langEvent);
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
        EditorTheme::setTheme(*qApp, EditorTheme::Theme::Light);
        reopened.refreshPresentation();
        QVERIFY(pointsNear(reopened.nodePosition(1), QPointF(480.0, 96.0), 0.5));
    }
};

QTEST_MAIN(BlueprintV2CanvasTest)
#include "tst_blueprint_v2_canvas.moc"
