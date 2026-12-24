#include "editor/blueprint_scene.h"

#include "editor/edge_item.h"
#include "editor/node_item.h"
#include "ui/theme.h"
#include <QPainter>

#include <QGraphicsPathItem>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneMouseEvent>
#include <QKeyEvent>
#include <QPainterPath>
#include <QPen>
#include <QApplication>
#include <QTimer>
#include <QUndoCommand>

#include <QSet>
#include <QStringList>
#include <QSignalBlocker>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

bool technicallyRepresentable(const BlueprintDocument &document)
{
    QSet<QString> nodeIds;
    for (const BlueprintNode &node : document.nodes) {
        if (node.id.isEmpty() || node.id != node.id.trimmed() || nodeIds.contains(node.id)) {
            return false;
        }
        nodeIds.insert(node.id);
    }
    QSet<QString> edgeIds;
    for (const BlueprintEdge &edge : document.edges) {
        if (edge.id.isEmpty() || edge.id != edge.id.trimmed() || edgeIds.contains(edge.id)
            || !nodeIds.contains(edge.source) || !nodeIds.contains(edge.target)) {
            return false;
        }
        edgeIds.insert(edge.id);
    }
    return true;
}

class SceneCommand final : public QUndoCommand
{
public:
    SceneCommand(QString text, std::function<void()> redo, std::function<void()> undo)
        : QUndoCommand(std::move(text))
        , m_redo(std::move(redo))
        , m_undo(std::move(undo))
    {
    }

    void redo() override { m_redo(); }
    void undo() override { m_undo(); }

private:
    std::function<void()> m_redo;
    std::function<void()> m_undo;
};

} // namespace

void BlueprintScene::drawBackground(QPainter *painter, const QRectF &rect)
{
    const auto &colors = EditorTheme::colors();
    painter->save();
    const QTransform transform = painter->worldTransform();
    const qreal scale = std::hypot(transform.m11(), transform.m12());
    QRectF paintRect = rect;
    if (scale > 0.0 && std::isfinite(scale)) {
        // At fractional display scales the device dirty region rounds outwards. Cover its
        // boundary pixels too; the painter's existing device clip still limits this partial paint.
        const qreal margin = 1.0 / scale;
        paintRect.adjust(-margin, -margin, margin, margin);
    }
    painter->fillRect(paintRect, colors.canvas);
    if (scale > 0.0 && std::isfinite(scale)) {
        qreal spacing = 24.0;
        while (spacing * scale < 16.0 || rect.width() / spacing > 512.0
               || rect.height() / spacing > 512.0)
            spacing *= 2.0;
        painter->setRenderHint(QPainter::Antialiasing, false);
        const auto drawLines = [&](qreal step, const QColor &color) {
            QPen pen(color, 0.0);
            painter->setPen(pen);
            const qreal startX = std::ceil(paintRect.left() / step) * step;
            const qreal startY = std::ceil(paintRect.top() / step) * step;
            for (int i = 0; i <= 512 && startX + i * step <= paintRect.right(); ++i)
                painter->drawLine(QPointF(startX + i * step, paintRect.top()),
                                  QPointF(startX + i * step, paintRect.bottom()));
            for (int i = 0; i <= 512 && startY + i * step <= paintRect.bottom(); ++i)
                painter->drawLine(QPointF(paintRect.left(), startY + i * step),
                                  QPointF(paintRect.right(), startY + i * step));
        };
        drawLines(spacing, colors.gridMinor);
        drawLines(spacing * 5.0, colors.gridMajor);
    }
    painter->restore();
}

BlueprintScene::BlueprintScene(BlueprintDocument *document, QObject *parent)
    : QGraphicsScene(parent)
    , m_document(document)
{
    Q_ASSERT(m_document);
    m_representable = technicallyRepresentable(*m_document);
    setSceneRect(-1000.0, -1000.0, 2000.0, 2000.0);
    if (!m_representable) {
        return;
    }
    for (qsizetype index = 0; index < m_document->nodes.size(); ++index) {
        const BlueprintNode &node = m_document->nodes.at(index);
        if (!hasNode(node.id)) {
            createNodeItem(node, QPointF(index * 240.0, 0.0));
        }
    }
    for (const BlueprintEdge &edge : m_document->edges) {
        if (!m_edges.contains(edge.id) && hasNode(edge.source) && hasNode(edge.target)) {
            createEdgeItem(edge);
        }
    }
}

bool BlueprintScene::addNode(const BlueprintNode &node, const QPointF &position)
{
    if (!m_representable || node.id.isEmpty() || node.id != node.id.trimmed() || hasNode(node.id)) {
        return false;
    }
    const qsizetype index = m_document->nodes.size();
    m_undoStack.push(new SceneCommand(tr("Add node"),
                                      [this, node, index, position] { addNodeDirect(node, index, position); },
                                      [this, id = node.id] { removeNodeDirect(id); }));
    return true;
}

bool BlueprintScene::deleteNode(const QString &nodeId)
{
    if (!m_representable) {
        return false;
    }
    const qsizetype index = nodeIndex(nodeId);
    if (index < 0) {
        return false;
    }
    const BlueprintNode node = m_document->nodes.at(index);
    QVector<IndexedEdge> edges;
    for (qsizetype edgeIndex = 0; edgeIndex < m_document->edges.size(); ++edgeIndex) {
        const BlueprintEdge &edge = m_document->edges.at(edgeIndex);
        if (edge.source == nodeId || edge.target == nodeId) {
            edges.append({edge, edgeIndex, m_edgeAnchors.value(edge.id)});
        }
    }
    const QPointF position = nodePosition(nodeId);
    m_undoStack.push(new SceneCommand(
        tr("Delete node"), [this, nodeId] { removeNodeDirect(nodeId); },
        [this, node, index, position, edges] {
            addNodeDirect(node, index, position);
            restoreEdgesDirect(edges);
        }));
    return true;
}

bool BlueprintScene::deleteEdge(const QString &edgeId)
{
    if (!m_representable) {
        return false;
    }
    const qsizetype index = edgeIndex(edgeId);
    if (index < 0) {
        return false;
    }
    const BlueprintEdge edge = m_document->edges.at(index);
    const auto anchors = m_edgeAnchors.value(edgeId);
    m_undoStack.push(new SceneCommand(
        tr("Delete edge"), [this, edgeId] { removeEdgeDirect(edgeId); },
        [this, edge, index, anchors] { addEdgeDirect(edge, index, anchors); }));
    return true;
}

bool BlueprintScene::deleteSelectedItems()
{
    if (!m_representable) {
        return false;
    }
    // Collect every id first: deleting items re-enters setSelected()/selectionChanged and
    // must not happen while selectedItems() is being walked. Items are unique, so the
    // collected ids are unique as well, and a repeated id would be a no-op anyway.
    QStringList nodeIds;
    QStringList edgeIds;
    for (QGraphicsItem *item : selectedItems()) {
        if (auto *node = dynamic_cast<NodeItem *>(item)) {
            nodeIds.append(node->nodeId());
        } else if (auto *edge = dynamic_cast<EdgeItem *>(item)) {
            edgeIds.append(edge->edgeId());
        }
    }
    if (nodeIds.isEmpty() && edgeIds.isEmpty()) {
        return false;
    }
    // Explicitly selected edges go first: deleting a node also removes its incident edges,
    // so an edge that is already gone only has to survive as its own undo command.
    bool deleted = false;
    for (const QString &edgeId : edgeIds) {
        deleted = deleteEdge(edgeId) || deleted;
    }
    for (const QString &nodeId : nodeIds) {
        deleted = deleteNode(nodeId) || deleted;
    }
    return deleted;
}

bool BlueprintScene::moveNode(const QString &nodeId, const QPointF &position)
{
    if (!m_representable || !hasNode(nodeId)) {
        return false;
    }
    const QPointF before = nodePosition(nodeId);
    if (before == position) {
        return false;
    }
    m_undoStack.push(new SceneCommand(tr("Move node"),
                                      [this, nodeId, position] { setNodePositionDirect(nodeId, position); },
                                      [this, nodeId, before] { setNodePositionDirect(nodeId, before); }));
    return true;
}

bool BlueprintScene::connectNodes(const QString &sourceId, const QString &targetId, const QString &label)
{
    return connectWithAnchors(sourceId, targetId, label, {});
}

bool BlueprintScene::connectWithAnchors(const QString &sourceId, const QString &targetId,
                                        const QString &label, BlueprintEdgeAnchors anchors)
{
    if (!m_representable || sourceId.isEmpty() || targetId.isEmpty() || sourceId == targetId
        || sourceId != sourceId.trimmed() || targetId != targetId.trimmed() || !hasNode(sourceId)
        || !hasNode(targetId)) {
        return false;
    }
    BlueprintEdge edge;
    edge.id = nextEdgeId();
    edge.source = sourceId;
    edge.target = targetId;
    edge.label = label;
    const qsizetype index = m_document->edges.size();
    m_undoStack.push(new SceneCommand(tr("Connect nodes"),
                                      [this, edge, index, anchors] { addEdgeDirect(edge, index, anchors); },
                                      [this, id = edge.id] { removeEdgeDirect(id); }));
    return true;
}

bool BlueprintScene::beginConnection(const QString &label)
{
    if (!m_representable) {
        cancelConnection();
        return false;
    }
    cancelPortDrag();
    m_connectionMode = true;
    ++m_connectionClickToken;
    m_recentConnectionClickNode.clear();
    m_connectionSource.clear();
    m_connectionLabel = label;
    return true;
}

void BlueprintScene::cancelConnection()
{
    m_connectionMode = false;
    ++m_connectionClickToken;
    m_recentConnectionClickNode.clear();
    m_connectionSource.clear();
    m_connectionLabel.clear();
    cancelPortDrag();
}

void BlueprintScene::setDragConnectionLabel(const QString &label)
{
    m_dragConnectionLabel = label;
}

bool BlueprintScene::chooseConnectionNode(const QString &nodeId)
{
    if (!m_representable || !m_connectionMode || !hasNode(nodeId)) {
        return false;
    }
    if (m_connectionSource.isEmpty()) {
        m_connectionSource = nodeId;
        return true;
    }
    if (m_connectionSource == nodeId) {
        return false;
    }
    const QString source = m_connectionSource;
    const QString label = m_connectionLabel;
    m_connectionSource.clear();
    m_connectionLabel.clear();
    m_connectionMode = false;
    return connectNodes(source, nodeId, label);
}

QString BlueprintScene::connectionSource() const
{
    return m_connectionSource;
}

bool BlueprintScene::editNodeText(const QString &nodeId, const QString &name, const QString &description)
{
    if (!m_representable) {
        return false;
    }
    const qsizetype index = nodeIndex(nodeId);
    if (index < 0) {
        return false;
    }
    BlueprintNode updated = m_document->nodes.at(index);
    updated.name = name;
    updated.description = description;
    return editNode(nodeId, updated);
}

bool BlueprintScene::editNode(const QString &nodeId, const BlueprintNode &updated)
{
    if (!m_representable) {
        return false;
    }
    const qsizetype index = nodeIndex(nodeId);
    if (index < 0 || updated.id != nodeId) {
        return false;
    }
    const BlueprintNode old = m_document->nodes.at(index);
    if (old == updated) {
        return false;
    }
    // A removed port falls back to the default row. Undo restores the exact previous row.
    QHash<QString, BlueprintEdgeAnchors> before, after;
    if (updated.outputs.size() < old.outputs.size() || updated.inputs.size() < old.inputs.size()) {
        for (const auto &edge : m_document->edges) {
            const auto original = m_edgeAnchors.value(edge.id);
            auto adjusted = original;
            if (edge.source == nodeId && adjusted.outputIndex >= updated.outputs.size())
                adjusted.outputIndex = 0;
            if (edge.target == nodeId && adjusted.inputIndex >= updated.inputs.size())
                adjusted.inputIndex = 0;
            if (adjusted == original) continue;
            before.insert(edge.id, original);
            after.insert(edge.id, adjusted);
        }
    }
    m_undoStack.push(new SceneCommand(
        tr("Edit node"), [this, nodeId, updated, after] { setNodeDirect(nodeId, updated, after); },
        [this, nodeId, old, before] { setNodeDirect(nodeId, old, before); }));
    return true;
}

bool BlueprintScene::isRepresentable() const
{
    return m_representable;
}

NodeItem *BlueprintScene::nodeItem(const QString &nodeId) const
{
    return m_nodes.value(nodeId, nullptr);
}

EdgeItem *BlueprintScene::edgeItem(const QString &edgeId) const
{
    return m_edges.value(edgeId, nullptr);
}

QPointF BlueprintScene::nodePosition(const QString &nodeId) const
{
    return m_layout.value(nodeId);
}

QHash<QString, QPointF> BlueprintScene::layoutSnapshot() const
{
    return m_layout;
}

BlueprintProject BlueprintScene::projectSnapshot() const
{
    return {*m_document, m_layout, m_edgeAnchors};
}

bool BlueprintScene::resetDocument(const BlueprintDocument &document, const QHash<QString, QPointF> &layout,
                                   QString *errorMessage)
{
    return resetProject({document, layout, {}}, errorMessage);
}

bool BlueprintScene::resetProject(const BlueprintProject &project, QString *errorMessage)
{
    if (!BlueprintProjectStore::validate(project, errorMessage)) return false;
    {
        const QSignalBlocker blocker(this);
        cancelConnection();
        m_dragConnectionLabel.clear();
        m_undoStack.clear();
        clear();
        m_nodes.clear();
        m_edges.clear();
        m_layout.clear();
        m_edgeAnchors.clear();
        *m_document = project.document;
        m_representable = true;
        for (qsizetype index = 0; index < m_document->nodes.size(); ++index) {
            const BlueprintNode &node = m_document->nodes.at(index);
            createNodeItem(node, project.layout.value(node.id, QPointF(index * 240.0, 0.0)));
        }
        for (const BlueprintEdge &edge : m_document->edges)
            createEdgeItem(edge, project.edgeAnchors.value(edge.id));
        m_undoStack.setClean();
    }
    notifySemanticChanged();
    return true;
}

QUndoStack *BlueprintScene::undoStack()
{
    return &m_undoStack;
}

void BlueprintScene::setSemanticChangeHandler(std::function<void()> handler)
{
    m_semanticChangeHandler = std::move(handler);
}

void BlueprintScene::contextMenuEvent(QGraphicsSceneContextMenuEvent *event)
{
    QGraphicsItem *target = itemAt(event->scenePos(), QTransform());
    // A right click makes an unselected object the current one without discarding a
    // selection the object already belongs to, so Delete keeps working on a multi selection.
    const auto selectIfUnselected = [this](QGraphicsItem *item) {
        if (!item->isSelected()) {
            clearSelection();
            item->setSelected(true);
        }
    };
    if (auto *node = dynamic_cast<NodeItem *>(target)) {
        selectIfUnselected(node);
    } else if (auto *edge = dynamic_cast<EdgeItem *>(target)) {
        selectIfUnselected(edge);
    } else {
        target = nullptr;
    }
    // The listener runs a nested menu loop, so hand the event back to the view first.
    event->accept();
    emit contextMenuRequested(target, event->screenPos(), event->scenePos());
}

void BlueprintScene::selectAllItems()
{
    for (NodeItem *node : m_nodes) {
        node->setSelected(true);
    }
    for (EdgeItem *edge : m_edges) {
        edge->setSelected(true);
    }
}

void BlueprintScene::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape && m_temporaryConnection) {
        cancelPortDrag();
        event->accept();
        return;
    }
    // Only reaches the scene while the canvas itself is focused, so text editors keep
    // Delete for editing their own content. The keypad modifier is not a modifier in the
    // sense of Ctrl/Shift, so keypad Del behaves like Del.
    if (event->key() == Qt::Key_Delete
        && (event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier
        && deleteSelectedItems()) {
        event->accept();
        return;
    }
    QGraphicsScene::keyPressEvent(event);
}

void BlueprintScene::mousePressEvent(QGraphicsSceneMouseEvent *event)
{
    // The right button only opens the context menu. Qt's default press handling clears the
    // selection when the press lands on empty canvas, which would silently drop a selection
    // the canvas menu still offers to act on.
    if (event->button() == Qt::RightButton) {
        cancelPortDrag();
        event->accept();
        return;
    }
    QGraphicsScene::mousePressEvent(event);
}

bool BlueprintScene::hasNode(const QString &nodeId) const
{
    return m_nodes.contains(nodeId);
}

qsizetype BlueprintScene::nodeIndex(const QString &nodeId) const
{
    for (qsizetype index = 0; index < m_document->nodes.size(); ++index) {
        if (m_document->nodes.at(index).id == nodeId) {
            return index;
        }
    }
    return -1;
}

qsizetype BlueprintScene::edgeIndex(const QString &edgeId) const
{
    for (qsizetype index = 0; index < m_document->edges.size(); ++index) {
        if (m_document->edges.at(index).id == edgeId) {
            return index;
        }
    }
    return -1;
}

QString BlueprintScene::nextEdgeId() const
{
    for (int number = 1;; ++number) {
        const QString id = QStringLiteral("edge-%1").arg(number);
        if (edgeIndex(id) < 0) {
            return id;
        }
    }
}

void BlueprintScene::createNodeItem(const BlueprintNode &node, const QPointF &position)
{
    auto *item = new NodeItem(node.id, node.name);
    item->setNode(node);
    item->setClickedHandler([this](const QString &id) { handleNodeClicked(id); });
    item->setPortDragHandlers(
        [this](const QString &id, int outputIndex) { beginPortDrag(id, outputIndex); },
        [this](const QPointF &position) { updatePortDrag(position); },
        [this](const QPointF &position) { finishPortDrag(position); });
    item->setDoubleClickedHandler([this](const QString &id) { handleNodeDoubleClicked(id); });
    item->setPositionChangedHandler([this](const QString &id) { handleItemPositionChanged(id); });
    item->setMoveFinishedHandler(
        [this](const QString &id, const QPointF &before, const QPointF &after) {
            handleItemMoveFinished(id, before, after);
        });
    addItem(item);
    m_nodes.insert(node.id, item);
    m_layout.insert(node.id, position);
    item->setPos(position);
}

void BlueprintScene::createEdgeItem(const BlueprintEdge &edge, BlueprintEdgeAnchors anchors)
{
    auto *item = new EdgeItem(edge.id, edge.source, edge.target, nodeItem(edge.source), nodeItem(edge.target),
                              anchors, edge.label);
    if (!(anchors == BlueprintEdgeAnchors{})) m_edgeAnchors.insert(edge.id, anchors);
    addItem(item);
    m_edges.insert(edge.id, item);
}

void BlueprintScene::addNodeDirect(const BlueprintNode &node, qsizetype index, const QPointF &position)
{
    if (!m_representable || node.id.isEmpty() || node.id != node.id.trimmed() || hasNode(node.id)) {
        return;
    }
    m_document->nodes.insert(index, node);
    createNodeItem(node, position);
    notifySemanticChanged();
}

void BlueprintScene::removeNodeDirect(const QString &nodeId, QVector<IndexedEdge> *removedEdges)
{
    const qsizetype index = nodeIndex(nodeId);
    if (index < 0) {
        return;
    }
    if (nodeId == m_connectionSource) {
        cancelConnection();
    }
    if (nodeId == m_portDragSource
        || (m_hoveredInputNode && m_hoveredInputNode->nodeId() == nodeId)) {
        cancelPortDrag();
    }

    QVector<IndexedEdge> localEdges;
    for (qsizetype edgePosition = 0; edgePosition < m_document->edges.size(); ++edgePosition) {
        const BlueprintEdge &edge = m_document->edges.at(edgePosition);
        if (edge.source == nodeId || edge.target == nodeId) {
            localEdges.append({edge, edgePosition, m_edgeAnchors.value(edge.id)});
        }
    }
    for (qsizetype edgePosition = localEdges.size() - 1; edgePosition >= 0; --edgePosition) {
        removeEdgeDirect(localEdges.at(edgePosition).edge.id);
    }
    if (removedEdges) {
        *removedEdges = localEdges;
    }

    NodeItem *item = m_nodes.take(nodeId);
    if (item) {
        removeItem(item);
        delete item;
    }
    m_layout.remove(nodeId);
    m_document->nodes.removeAt(index);
    notifySemanticChanged();
}

void BlueprintScene::restoreEdgesDirect(const QVector<IndexedEdge> &edges)
{
    for (const IndexedEdge &indexedEdge : edges) {
        addEdgeDirect(indexedEdge.edge, indexedEdge.index, indexedEdge.anchors);
    }
}

void BlueprintScene::addEdgeDirect(const BlueprintEdge &edge, qsizetype index, BlueprintEdgeAnchors anchors)
{
    if (!m_representable || edge.id.isEmpty() || edge.id != edge.id.trimmed() || m_edges.contains(edge.id)
        || !hasNode(edge.source) || !hasNode(edge.target)) {
        return;
    }
    m_document->edges.insert(index, edge);
    createEdgeItem(edge, anchors);
}

void BlueprintScene::removeEdgeDirect(const QString &edgeId)
{
    const qsizetype index = edgeIndex(edgeId);
    if (index < 0) {
        return;
    }
    EdgeItem *item = m_edges.take(edgeId);
    m_edgeAnchors.remove(edgeId);
    if (item) {
        removeItem(item);
        delete item;
    }
    m_document->edges.removeAt(index);
}

void BlueprintScene::setNodePositionDirect(const QString &nodeId, const QPointF &position)
{
    NodeItem *item = nodeItem(nodeId);
    if (!item) {
        return;
    }
    m_layout.insert(nodeId, position);
    item->setPos(position);
    updateEdgesForNode(nodeId);
}

void BlueprintScene::setNodeDirect(const QString &nodeId, const BlueprintNode &node,
                                   const QHash<QString, BlueprintEdgeAnchors> &changedAnchors)
{
    const qsizetype index = nodeIndex(nodeId);
    if (index < 0 || node.id != nodeId) {
        return;
    }
    if (nodeId == m_portDragSource || (m_hoveredInputNode && m_hoveredInputNode->nodeId() == nodeId))
        cancelPortDrag();
    for (auto it = changedAnchors.cbegin(); it != changedAnchors.cend(); ++it) {
        if (it.value() == BlueprintEdgeAnchors{}) m_edgeAnchors.remove(it.key());
        else m_edgeAnchors.insert(it.key(), it.value());
    }
    m_document->nodes[index] = node;
    if (NodeItem *item = nodeItem(nodeId)) {
        item->setNode(node);
    }
    updateEdgesForNode(nodeId);
    notifySemanticChanged();
}

void BlueprintScene::updateEdgesForNode(const QString &nodeId)
{
    for (const BlueprintEdge &edge : m_document->edges) {
        if (edge.source == nodeId || edge.target == nodeId) {
            if (EdgeItem *item = edgeItem(edge.id)) {
                item->updatePath(m_edgeAnchors.value(edge.id));
            }
        }
    }
}

void BlueprintScene::handleItemPositionChanged(const QString &nodeId)
{
    if (NodeItem *item = nodeItem(nodeId)) {
        m_layout.insert(nodeId, item->pos());
        updateEdgesForNode(nodeId);
        emit layoutChanged();
    }
}

void BlueprintScene::handleItemMoveFinished(const QString &nodeId, const QPointF &before, const QPointF &after)
{
    if (hasNode(nodeId) && before != after) {
        m_undoStack.push(new SceneCommand(
            tr("Move node"), [this, nodeId, after] { setNodePositionDirect(nodeId, after); },
            [this, nodeId, before] { setNodePositionDirect(nodeId, before); }));
    }
}

void BlueprintScene::handleNodeClicked(const QString &nodeId)
{
    if (m_connectionMode) {
        chooseConnectionNode(nodeId);
        rememberConnectionClick(nodeId);
    }
}

void BlueprintScene::rememberConnectionClick(const QString &nodeId)
{
    m_recentConnectionClickNode = nodeId;
    const quint64 token = ++m_connectionClickToken;
    QTimer::singleShot(QApplication::doubleClickInterval(), this, [this, token] {
        if (token == m_connectionClickToken) {
            m_recentConnectionClickNode.clear();
        }
    });
}

void BlueprintScene::beginPortDrag(const QString &nodeId, int outputIndex)
{
    NodeItem *source = nodeItem(nodeId);
    if (!m_representable || !source || outputIndex < 0) {
        return;
    }
    const bool replacingConnectionClick = m_connectionMode;
    cancelConnection();
    if (replacingConnectionClick) {
        rememberConnectionClick(nodeId);
    }
    m_portDragSource = nodeId;
    m_portDragOutput = outputIndex;
    m_temporaryConnection = addPath(QPainterPath(),
                                    QPen(EditorTheme::colors().accent, 2.0, Qt::DashLine,
                                         Qt::RoundCap, Qt::RoundJoin));
    m_temporaryConnection->setData(0, QStringLiteral("portConnectionPreview"));
    m_temporaryConnection->setZValue(-0.5);
    updateTemporaryConnection(source->outputAnchor(outputIndex));
}

void BlueprintScene::updatePortDrag(const QPointF &scenePosition)
{
    if (!m_temporaryConnection) {
        return;
    }
    updateTemporaryConnection(scenePosition);
    int inputIndex = -1;
    NodeItem *target = inputTargetAt(scenePosition, &inputIndex);
    setHoveredInput(target, inputIndex);
}

void BlueprintScene::finishPortDrag(const QPointF &scenePosition)
{
    if (!m_temporaryConnection) {
        return;
    }
    updatePortDrag(scenePosition);
    const QString sourceId = m_portDragSource;
    const QString targetId = m_hoveredInputNode ? m_hoveredInputNode->nodeId() : QString();
    const QString label = m_dragConnectionLabel;
    const BlueprintEdgeAnchors anchors{m_portDragOutput, m_hoveredInputPort};
    cancelPortDrag();
    if (!targetId.isEmpty()) {
        connectWithAnchors(sourceId, targetId, label, anchors);
    }
}

void BlueprintScene::cancelPortDrag()
{
    if (NodeItem *source = nodeItem(m_portDragSource)) {
        source->cancelPortDrag();
    }
    setHoveredInput(nullptr, -1);
    if (m_temporaryConnection) {
        removeItem(m_temporaryConnection);
        delete m_temporaryConnection;
        m_temporaryConnection = nullptr;
    }
    m_portDragSource.clear();
    m_portDragOutput = -1;
}

NodeItem *BlueprintScene::inputTargetAt(const QPointF &scenePosition, int *inputIndex) const
{
    for (NodeItem *node : m_nodes) {
        if (!node || node->nodeId() == m_portDragSource) {
            continue;
        }
        const int index = node->inputPortAt(node->mapFromScene(scenePosition));
        if (index >= 0) {
            if (inputIndex) {
                *inputIndex = index;
            }
            return node;
        }
    }
    if (inputIndex) {
        *inputIndex = -1;
    }
    return nullptr;
}

void BlueprintScene::setHoveredInput(NodeItem *node, int inputIndex)
{
    if (m_hoveredInputNode == node && m_hoveredInputPort == inputIndex) {
        return;
    }
    if (m_hoveredInputNode) {
        m_hoveredInputNode->setHighlightedInputPort(-1);
    }
    m_hoveredInputNode = node;
    m_hoveredInputPort = node ? inputIndex : -1;
    if (m_hoveredInputNode) {
        m_hoveredInputNode->setHighlightedInputPort(inputIndex);
    }
}

void BlueprintScene::updateTemporaryConnection(const QPointF &endPosition)
{
    NodeItem *source = nodeItem(m_portDragSource);
    if (!source || !m_temporaryConnection) {
        cancelPortDrag();
        return;
    }
    const QPointF start = source->outputAnchor(m_portDragOutput);
    const qreal controlDistance = std::max(48.0, std::abs(endPosition.x() - start.x()) * 0.5);
    QPainterPath path(start);
    path.cubicTo(start + QPointF(controlDistance, 0.0),
                 endPosition - QPointF(controlDistance, 0.0), endPosition);
    m_temporaryConnection->setPath(path);
}

void BlueprintScene::handleNodeDoubleClicked(const QString &nodeId)
{
    if (!m_representable || !hasNode(nodeId)) {
        return;
    }
    if (m_recentConnectionClickNode == nodeId) {
        ++m_connectionClickToken;
        m_recentConnectionClickNode.clear();
        return;
    }
    emit nodeEditRequested(nodeId);
}

void BlueprintScene::notifySemanticChanged()
{
    if (m_semanticChangeHandler) {
        m_semanticChangeHandler();
    }
}
