#include "app/blueprint_v2_view.h"
#include "ui/theme.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QGraphicsLineItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsSceneHoverEvent>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsTextItem>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPair>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyleOptionGraphicsItem>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

constexpr qreal NodeWidth = 336.0;
constexpr qreal NodeHeaderHeight = 28.0;
constexpr qreal PortBaseY = 118.0;
constexpr qreal PortRowPitch = 40.0;
constexpr qreal PortRadius = 5.0;
constexpr qreal DefaultHorizontalPitch = 384.0;
constexpr qreal DefaultVerticalGap = 96.0;
constexpr qreal MinRestoreZoom = 0.1;
constexpr qreal MaxRestoreZoom = 4.0;
constexpr qreal ScenePadding = 2000.0;

qreal clampInteractiveZoom(qreal zoom)
{
    return std::clamp(zoom, BlueprintV2View::MinZoom, BlueprintV2View::MaxZoom);
}

qreal clampRestoredZoom(qreal zoom)
{
    return std::clamp(zoom, MinRestoreZoom, MaxRestoreZoom);
}

bool isFinitePoint(const QPointF &point)
{
    return std::isfinite(point.x()) && std::isfinite(point.y())
           && std::fabs(point.x()) <= 1.0e7 && std::fabs(point.y()) <= 1.0e7;
}

bool isValidPersistableId(const QString &id)
{
    if (id.isEmpty() || id.size() > 4096 || id != id.trimmed()) {
        return false;
    }
    for (const QChar c : id) {
        const ushort code = c.unicode();
        if (code < 0x20 || code == 0x7f) {
            return false;
        }
    }
    return true;
}

qreal snapCoord(qreal value)
{
    return std::round(value / BlueprintV2View::GridStep) * BlueprintV2View::GridStep;
}

QPointF snapToGrid(const QPointF &point)
{
    return QPointF(snapCoord(point.x()), snapCoord(point.y()));
}

class V2GraphicsScene final : public QGraphicsScene
{
public:
    using QGraphicsScene::QGraphicsScene;

protected:
    void drawBackground(QPainter *painter, const QRectF &rect) override
    {
        const auto &colors = EditorTheme::colors();
        painter->save();
        const QTransform transform = painter->worldTransform();
        const qreal scale = std::hypot(transform.m11(), transform.m12());
        QRectF paintRect = rect;
        if (scale > 0.0 && std::isfinite(scale)) {
            const qreal margin = 1.0 / scale;
            paintRect.adjust(-margin, -margin, margin, margin);
        }
        painter->fillRect(paintRect, colors.canvas);
        if (scale > 0.0 && std::isfinite(scale)) {
            qreal spacing = BlueprintV2View::GridStep;
            while (spacing * scale < 16.0 || rect.width() / spacing > 512.0
                   || rect.height() / spacing > 512.0) {
                spacing *= 2.0;
            }
            painter->setRenderHint(QPainter::Antialiasing, false);
            const auto drawLines = [&](qreal step, const QColor &color) {
                painter->setPen(QPen(color, 0.0));
                const qreal startX = std::ceil(paintRect.left() / step) * step;
                const qreal startY = std::ceil(paintRect.top() / step) * step;
                for (int i = 0; i <= 512 && startX + i * step <= paintRect.right(); ++i) {
                    const qreal x = startX + i * step;
                    painter->drawLine(QPointF(x, paintRect.top()), QPointF(x, paintRect.bottom()));
                }
                for (int i = 0; i <= 512 && startY + i * step <= paintRect.bottom(); ++i) {
                    const qreal y = startY + i * step;
                    painter->drawLine(QPointF(paintRect.left(), y), QPointF(paintRect.right(), y));
                }
            };
            drawLines(spacing, colors.gridMinor);
            drawLines(spacing * 5.0, colors.gridMajor);
        }
        painter->restore();
    }
};

class V2EdgeItem;
class V2NodeItem;

} // namespace

struct BlueprintV2GroupDragState
{
    bool active = false;
    bool moved = false;
    V2NodeItem *anchorNode = nullptr;
    QPointF anchorStartPos;
    QPointF pressScenePos;
    QVector<QPair<V2NodeItem *, QPointF>> members;

    void reset()
    {
        active = false;
        moved = false;
        anchorNode = nullptr;
        anchorStartPos = QPointF();
        pressScenePos = QPointF();
        members.clear();
    }
};

namespace {

class V2NodeItem final : public QGraphicsRectItem
{
public:
    struct PortVisual {
        bool isOutput = false;
        qreal localY = PortBaseY;
    };

    V2NodeItem(int sourceIndex,
               bool known,
               bool duplicateId,
               const QRectF &rect,
               const QString &labelText,
               QVector<PortVisual> ports,
               std::shared_ptr<BlueprintV2GroupDragState> groupDrag,
               std::function<bool()> gridSnapQuery,
               std::function<void(int, const QPointF &)> positionCallback)
        : QGraphicsRectItem(rect)
        , m_sourceIndex(sourceIndex)
        , m_known(known)
        , m_duplicateId(duplicateId)
        , m_ports(std::move(ports))
        , m_groupDrag(std::move(groupDrag))
        , m_gridSnapQuery(std::move(gridSnapQuery))
        , m_positionCallback(std::move(positionCallback))
    {
        setData(0, sourceIndex);
        setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
        setAcceptHoverEvents(true);
        setZValue(1.0);

        // Keep QGraphicsTextItem as childItems().first() for readability checks and text queries.
        m_label = new QGraphicsTextItem(labelText, this);
        m_label->setDefaultTextColor(EditorTheme::colors().text);
        m_label->setTextWidth(rect.width() - 16.0);
        m_label->setPos(8.0, 6.0);
        m_label->setAcceptedMouseButtons(Qt::NoButton);

        const qreal neededHeight = std::max(rect.height(), m_label->boundingRect().height() + 18.0);
        if (neededHeight > rect.height()) {
            setRect(QRectF(0.0, 0.0, rect.width(), neededHeight));
        }

        if (m_duplicateId) {
            setToolTip(BlueprintV2View::tr(
                "Duplicate node ID — movable in session via source index, omitted when saving layout."));
        }
    }

    int sourceIndex() const { return m_sourceIndex; }
    bool isKnown() const { return m_known; }
    bool isDuplicateId() const { return m_duplicateId; }

    void setPosSuppressed(const QPointF &position)
    {
        m_suppressSnap = true;
        setPos(position);
        m_suppressSnap = false;
    }

    void addEdge(V2EdgeItem *edge)
    {
        if (edge && !m_edges.contains(edge)) {
            m_edges.append(edge);
        }
    }

    void clearEdges()
    {
        m_edges.clear();
    }

    QPointF portScenePos(int portIndex) const
    {
        if (portIndex < 0 || portIndex >= m_ports.size()) {
            return mapToScene(rect().center());
        }
        const PortVisual &port = m_ports.at(portIndex);
        const qreal localX = port.isOutput ? rect().width() : 0.0;
        return mapToScene(QPointF(localX, port.localY));
    }

    QRectF boundingRect() const override
    {
        return rect().adjusted(-PortRadius - 2.0, -3.0, PortRadius + 2.0, 3.0);
    }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override
    {
        Q_UNUSED(option);
        Q_UNUSED(widget);

        const auto &colors = EditorTheme::colors();
        const QRectF r = rect();
        const bool selected = isSelected();

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        QPainterPath cardPath;
        cardPath.addRoundedRect(r, 6.0, 6.0);

        // Card background.
        const QColor bodyColor = selected ? colors.nodeSelectedBody
                                          : (m_hovered ? colors.nodeHover : colors.nodeBody);
        painter->fillPath(cardPath, bodyColor);

        // Distinct Known vs Unknown header band clipped inside the card corners.
        painter->save();
        painter->setClipPath(cardPath);
        const QRectF headerRect(r.left(), r.top(), r.width(), NodeHeaderHeight);
        painter->fillRect(headerRect, m_known ? colors.nodeHeader : colors.surfaceAlt);
        painter->setPen(QPen(colors.border, 1.0));
        painter->drawLine(QPointF(r.left(), NodeHeaderHeight), QPointF(r.right(), NodeHeaderHeight));
        painter->restore();

        // Card border: solid for KnownNode, dashed for UnknownNode; accent highlight on selection.
        QPen borderPen(selected ? colors.selection
                                : (m_hovered ? colors.accent
                                             : (m_known ? colors.nodeBorder : colors.textMuted)),
                       selected ? 2.5 : 2.0);
        borderPen.setStyle(m_known ? Qt::SolidLine : Qt::DashLine);
        painter->setPen(borderPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(cardPath);

        // Port anchor indicators on left (in) and right (out) edges.
        for (const PortVisual &port : m_ports) {
            const QPointF center(port.isOutput ? r.width() : 0.0, port.localY);
            painter->setPen(QPen(colors.nodeBody, 1.5));
            painter->setBrush(port.isOutput ? colors.portOutput : colors.portInput);
            painter->drawEllipse(center, PortRadius, PortRadius);
        }

        painter->restore();
    }

protected:
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override
    {
        m_hovered = true;
        update();
        QGraphicsRectItem::hoverEnterEvent(event);
    }

    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override
    {
        m_hovered = false;
        update();
        QGraphicsRectItem::hoverLeaveEvent(event);
    }

    void mousePressEvent(QGraphicsSceneMouseEvent *event) override
    {
        QGraphicsRectItem::mousePressEvent(event);
        if (event->button() == Qt::LeftButton && m_groupDrag && isSelected()) {
            m_groupDrag->reset();
            m_groupDrag->active = true;
            m_groupDrag->anchorNode = this;
            m_groupDrag->anchorStartPos = pos();
            m_groupDrag->pressScenePos = event->scenePos();
            bool hasAnchor = false;
            if (scene()) {
                for (QGraphicsItem *selected : scene()->selectedItems()) {
                    if (auto *node = dynamic_cast<V2NodeItem *>(selected)) {
                        m_groupDrag->members.append({node, node->pos()});
                        if (node == this) {
                            hasAnchor = true;
                        }
                    }
                }
            }
            if (!hasAnchor) {
                m_groupDrag->members.append({this, pos()});
            }
        }
    }

    void mouseMoveEvent(QGraphicsSceneMouseEvent *event) override
    {
        if (m_groupDrag && m_groupDrag->active && m_groupDrag->anchorNode == this
            && (event->buttons() & Qt::LeftButton)) {
            const QPointF rawDelta = event->scenePos() - m_groupDrag->pressScenePos;
            QPointF anchorTarget = m_groupDrag->anchorStartPos + rawDelta;
            if (m_gridSnapQuery && m_gridSnapQuery()) {
                anchorTarget = snapToGrid(anchorTarget);
            }
            const QPointF commonDelta = anchorTarget - m_groupDrag->anchorStartPos;
            if (rawDelta.manhattanLength() > 0.0 || commonDelta.manhattanLength() > 0.0) {
                m_groupDrag->moved = true;
            }
            for (const auto &entry : m_groupDrag->members) {
                if (entry.first) {
                    entry.first->setPosSuppressed(entry.second + commonDelta);
                }
            }
            event->accept();
            return;
        }
        QGraphicsRectItem::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override
    {
        const bool wasGroupDrag = m_groupDrag && m_groupDrag->active
                                  && m_groupDrag->anchorNode == this && m_groupDrag->moved;
        if (m_groupDrag && m_groupDrag->anchorNode == this) {
            m_groupDrag->reset();
        }
        if (wasGroupDrag) {
            event->accept();
            return;
        }
        QGraphicsRectItem::mouseReleaseEvent(event);
    }

    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;

private:
    int m_sourceIndex = -1;
    bool m_known = false;
    bool m_duplicateId = false;
    bool m_hovered = false;
    bool m_suppressSnap = false;
    QGraphicsTextItem *m_label = nullptr;
    QVector<PortVisual> m_ports;
    QVector<V2EdgeItem *> m_edges;
    std::shared_ptr<BlueprintV2GroupDragState> m_groupDrag;
    std::function<bool()> m_gridSnapQuery;
    std::function<void(int, const QPointF &)> m_positionCallback;
};

class V2EdgeItem final : public QGraphicsLineItem
{
public:
    V2EdgeItem(V2NodeItem *sourceNode,
               int sourcePortIndex,
               V2NodeItem *targetNode,
               int targetPortIndex,
               bool isChannel,
               const QString &labelText)
        : m_sourceNode(sourceNode)
        , m_sourcePortIndex(sourcePortIndex)
        , m_targetNode(targetNode)
        , m_targetPortIndex(targetPortIndex)
        , m_isChannel(isChannel)
    {
        setZValue(-1.0);
        setAcceptedMouseButtons(Qt::NoButton);
        applyThemeColors();

        m_labelItem = new QGraphicsTextItem(labelText, this);
        m_labelItem->setDefaultTextColor(EditorTheme::colors().textMuted);
        m_labelItem->setTextWidth(250.0);
        m_labelItem->setAcceptedMouseButtons(Qt::NoButton);

        updateEndpoints();
    }

    void applyThemeColors()
    {
        const auto &colors = EditorTheme::colors();
        QPen edgePen(m_isChannel ? colors.accent : colors.edge, 2.0);
        if (m_isChannel) {
            edgePen.setStyle(Qt::DashLine);
        }
        setPen(edgePen);
        if (m_labelItem) {
            m_labelItem->setDefaultTextColor(colors.textMuted);
        }
    }

    void updateEndpoints()
    {
        if (!m_sourceNode || !m_targetNode) {
            return;
        }
        const QPointF p1 = m_sourceNode->portScenePos(m_sourcePortIndex);
        const QPointF p2 = m_targetNode->portScenePos(m_targetPortIndex);
        setLine(QLineF(p1, p2));
        if (m_labelItem) {
            m_labelItem->setPos((p1 + p2) * 0.5);
        }
    }

private:
    V2NodeItem *m_sourceNode = nullptr;
    int m_sourcePortIndex = 0;
    V2NodeItem *m_targetNode = nullptr;
    int m_targetPortIndex = 0;
    bool m_isChannel = false;
    QGraphicsTextItem *m_labelItem = nullptr;
};

QVariant V2NodeItem::itemChange(GraphicsItemChange change, const QVariant &value)
{
    if (change == ItemPositionChange && !m_suppressSnap
        && (!m_groupDrag || !m_groupDrag->active)
        && m_gridSnapQuery && m_gridSnapQuery()) {
        return snapToGrid(value.toPointF());
    }
    if (change == ItemPositionHasChanged) {
        for (V2EdgeItem *edge : m_edges) {
            if (edge) {
                edge->updateEndpoints();
            }
        }
        if (m_positionCallback) {
            m_positionCallback(m_sourceIndex, pos());
        }
    }
    return QGraphicsRectItem::itemChange(change, value);
}

bool isNodeOrChild(QGraphicsItem *item)
{
    for (QGraphicsItem *cursor = item; cursor; cursor = cursor->parentItem()) {
        if (dynamic_cast<V2NodeItem *>(cursor)) {
            return true;
        }
    }
    return false;
}

class V2GraphicsView final : public QGraphicsView
{
public:
    V2GraphicsView(QGraphicsScene *scene,
                   std::function<void(const QPointF &, double)> prepareZoomCallback,
                   std::function<void()> viewportChangedCallback,
                   std::function<void(const QPoint &)> contextMenuCallback,
                   std::function<void()> selectAllCallback,
                   std::function<void()> resetViewCallback,
                   QWidget *parent = nullptr)
        : QGraphicsView(scene, parent)
        , m_prepareZoomCallback(std::move(prepareZoomCallback))
        , m_viewportChangedCallback(std::move(viewportChangedCallback))
        , m_contextMenuCallback(std::move(contextMenuCallback))
        , m_selectAllCallback(std::move(selectAllCallback))
        , m_resetViewCallback(std::move(resetViewCallback))
    {
        setRenderHint(QPainter::Antialiasing);
        setDragMode(QGraphicsView::RubberBandDrag);
        setViewportUpdateMode(QGraphicsView::BoundingRectViewportUpdate);
        setResizeAnchor(QGraphicsView::AnchorViewCenter);
        setTransformationAnchor(QGraphicsView::AnchorViewCenter);
    }

    void zoomByFactor(qreal factor, const QPoint &viewportAnchor)
    {
        const qreal current = transform().m11();
        if (current <= 0.0 || !std::isfinite(current)) {
            return;
        }
        const qreal target = clampInteractiveZoom(current * factor);
        const QPointF anchoredScenePoint = mapToScene(viewportAnchor);
        if (m_prepareZoomCallback) {
            m_prepareZoomCallback(anchoredScenePoint, target);
        }
        if (!qFuzzyCompare(current, target)) {
            setTransform(QTransform::fromScale(target, target));
        }
        const QPoint drift = mapFromScene(anchoredScenePoint) - viewportAnchor;
        if (!drift.isNull()) {
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() + drift.x());
            verticalScrollBar()->setValue(verticalScrollBar()->value() + drift.y());
        }
        if (m_panStarted) {
            m_panAnchor = viewportAnchor;
        }
        if (m_viewportChangedCallback) {
            m_viewportChangedCallback();
        }
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        endPan();
        const QPoint position = event->position().toPoint();
        if (event->button() == Qt::MiddleButton
            || (event->button() == Qt::LeftButton && m_spaceHeld)) {
            m_panArmed = true;
            m_panButton = event->button();
            m_panAnchor = position;
            viewport()->setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && !rubberBandRequested(event)
            && isEmptyCanvas(position)) {
            m_panArmed = true;
            m_panButton = Qt::LeftButton;
            m_panAnchor = position;
            viewport()->setCursor(Qt::ClosedHandCursor);
            // Forward press with NoDrag so clicking empty canvas still clears selection and focuses.
            const DragMode mode = dragMode();
            setDragMode(NoDrag);
            QGraphicsView::mousePressEvent(event);
            setDragMode(mode);
            return;
        }
        QGraphicsView::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_panArmed || !event->buttons().testFlag(m_panButton)) {
            endPan();
            QGraphicsView::mouseMoveEvent(event);
            return;
        }
        const QPoint position = event->position().toPoint();
        if (!m_panStarted
            && (position - m_panAnchor).manhattanLength() < QApplication::startDragDistance()) {
            event->accept();
            return;
        }
        m_panStarted = true;
        const QPoint delta = position - m_panAnchor;
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        m_panAnchor = position;
        if (m_viewportChangedCallback) {
            m_viewportChangedCallback();
        }
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        const bool wasMiddlePan = m_panArmed && m_panButton == Qt::MiddleButton
                                  && event->button() == Qt::MiddleButton;
        endPan();
        if (wasMiddlePan) {
            event->accept();
            return;
        }
        QGraphicsView::mouseReleaseEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (event->angleDelta().y() == 0) {
            QGraphicsView::wheelEvent(event);
            return;
        }
        const qreal factor = event->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
        zoomByFactor(factor, event->position().toPoint());
        event->accept();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
            m_spaceHeld = true;
            if (!m_panArmed) {
                viewport()->setCursor(Qt::OpenHandCursor);
            }
            event->accept();
            return;
        }
        if (event->matches(QKeySequence::SelectAll)) {
            if (m_selectAllCallback) {
                m_selectAllCallback();
            }
            event->accept();
            return;
        }
        if (event->modifiers() & Qt::ControlModifier) {
            if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
                zoomByFactor(1.15, viewport()->rect().center());
                event->accept();
                return;
            }
            if (event->key() == Qt::Key_Minus) {
                zoomByFactor(1.0 / 1.15, viewport()->rect().center());
                event->accept();
                return;
            }
            if (event->key() == Qt::Key_0) {
                if (m_resetViewCallback) {
                    m_resetViewCallback();
                }
                event->accept();
                return;
            }
        }
        QGraphicsView::keyPressEvent(event);
    }

    void keyReleaseEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
            m_spaceHeld = false;
            if (!m_panArmed) {
                viewport()->unsetCursor();
            }
            event->accept();
            return;
        }
        QGraphicsView::keyReleaseEvent(event);
    }

    void focusOutEvent(QFocusEvent *event) override
    {
        m_spaceHeld = false;
        endPan();
        QGraphicsView::focusOutEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent *event) override
    {
        if (m_contextMenuCallback) {
            m_contextMenuCallback(event->globalPos());
            event->accept();
            return;
        }
        QGraphicsView::contextMenuEvent(event);
    }

private:
    static bool rubberBandRequested(QMouseEvent *event)
    {
        return (event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) != 0;
    }

    bool isEmptyCanvas(const QPoint &viewportPosition) const
    {
        if (!scene()) {
            return false;
        }
        return !isNodeOrChild(scene()->itemAt(mapToScene(viewportPosition), transform()));
    }

    void endPan()
    {
        const bool wasPanning = m_panArmed || m_panStarted;
        m_panArmed = false;
        m_panStarted = false;
        m_panButton = Qt::NoButton;
        if (wasPanning) {
            if (m_spaceHeld) {
                viewport()->setCursor(Qt::OpenHandCursor);
            } else {
                viewport()->unsetCursor();
            }
        }
    }

    QPoint m_panAnchor;
    Qt::MouseButton m_panButton = Qt::NoButton;
    bool m_panArmed = false;
    bool m_panStarted = false;
    bool m_spaceHeld = false;
    std::function<void(const QPointF &, double)> m_prepareZoomCallback;
    std::function<void()> m_viewportChangedCallback;
    std::function<void(const QPoint &)> m_contextMenuCallback;
    std::function<void()> m_selectAllCallback;
    std::function<void()> m_resetViewCallback;
};

} // namespace

BlueprintV2View::BlueprintV2View(QWidget *parent)
    : QWidget(parent)
    , m_groupDrag(std::make_shared<BlueprintV2GroupDragState>())
{
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(EditorTheme::SpaceSmall);
    m_banner = new QLabel(this);
    m_banner->setObjectName(QStringLiteral("v2ReadOnlyBanner"));
    m_banner->setWordWrap(true);
    m_banner->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_banner->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_banner);

    auto *actionsRow = new QHBoxLayout;
    actionsRow->setContentsMargins(0, 0, 0, 0);
    actionsRow->setSpacing(EditorTheme::SpaceMedium);

    m_gridSnapCheck = new QCheckBox(tr("Snap to grid"), this);
    m_gridSnapCheck->setObjectName(QStringLiteral("v2GridSnapCheckBox"));
    m_gridSnapCheck->setChecked(m_gridSnapEnabled);
    connect(m_gridSnapCheck, &QCheckBox::toggled, this, &BlueprintV2View::setGridSnapEnabled);
    actionsRow->addWidget(m_gridSnapCheck);

    m_saveLayoutButton = new QPushButton(tr("Save layout"), this);
    m_saveLayoutButton->setObjectName(QStringLiteral("v2SaveLayoutButton"));
    m_saveLayoutButton->setEnabled(false);
    connect(m_saveLayoutButton, &QPushButton::clicked, this, &BlueprintV2View::saveLayoutRequested);
    actionsRow->addWidget(m_saveLayoutButton);

    actionsRow->addStretch(1);

    m_editButton = new QPushButton(tr("Edit v2 values…"), this);
    m_editButton->setObjectName(QStringLiteral("v2EditValuesButton"));
    connect(m_editButton, &QPushButton::clicked, this, &BlueprintV2View::editRequested);
    actionsRow->addWidget(m_editButton);
    layout->addLayout(actionsRow);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("v2OperationStatus"));
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->hide();
    layout->addWidget(m_status);

    m_layoutStatus = new QLabel(this);
    m_layoutStatus->setObjectName(QStringLiteral("v2LayoutStatus"));
    m_layoutStatus->setWordWrap(true);
    m_layoutStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_layoutStatus->hide();
    layout->addWidget(m_layoutStatus);

    auto *split = new QSplitter(this);
    layout->addWidget(split, 1);

    m_scene = new V2GraphicsScene(this);
    m_view = new V2GraphicsView(
        m_scene,
        [this](const QPointF &anchor, double targetZoom) {
            expandSceneRect(&anchor, targetZoom);
        },
        [this] { handleUserViewportChanged(); },
        [this](const QPoint &globalPos) { showCanvasContextMenu(globalPos); },
        [this] { selectAllNodes(); },
        [this] { resetView(); },
        split);
    m_view->setObjectName(QStringLiteral("v2GraphicsView"));

    connect(m_view->horizontalScrollBar(), &QScrollBar::actionTriggered, this, [this](int) {
        handleUserViewportChanged();
    });
    connect(m_view->verticalScrollBar(), &QScrollBar::actionTriggered, this, [this](int) {
        handleUserViewportChanged();
    });

    auto *details = new QSplitter(Qt::Vertical, split);
    m_properties = new QPlainTextEdit(details);
    m_properties->setReadOnly(true);
    m_properties->setObjectName(QStringLiteral("v2Properties"));
    m_diagnostics = new QPlainTextEdit(details);
    m_diagnostics->setReadOnly(true);
    m_diagnostics->setObjectName(QStringLiteral("v2Diagnostics"));

    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    split->setSizes({660, 400});

    connect(m_scene, &QGraphicsScene::selectionChanged, this, &BlueprintV2View::showSelection);
    updateBannerAndButtons();
}

BlueprintV2View::~BlueprintV2View()
{
    disconnect(m_scene, nullptr, this, nullptr);
    clearSceneItems();
}

void BlueprintV2View::openDocument(const QJsonObject &reply, const BlueprintV2Layout *savedLayout)
{
    m_reply = reply;
    m_hasDocument = true;
    m_sessionPositions.clear();
    m_layoutDirty = false;
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;

    rebuildScene(/*preservePositions=*/false,
                 /*preserveSelection=*/false,
                 /*preserveViewport=*/false,
                 savedLayout);
}

void BlueprintV2View::setReply(const QJsonObject &reply)
{
    if (!m_hasDocument) {
        openDocument(reply, nullptr);
        return;
    }
    m_reply = reply;
    rebuildScene(/*preservePositions=*/true,
                 /*preserveSelection=*/true,
                 /*preserveViewport=*/true,
                 nullptr);
}

void BlueprintV2View::refreshPresentation()
{
    if (!m_hasDocument) {
        updateBannerAndButtons();
        m_scene->update();
        return;
    }
    rebuildScene(/*preservePositions=*/true,
                 /*preserveSelection=*/true,
                 /*preserveViewport=*/true,
                 nullptr);
}

void BlueprintV2View::clearDocument()
{
    m_reply = {};
    m_hasDocument = false;
    m_sessionPositions.clear();
    m_layoutDirty = false;
    m_layoutSaveEnabled = false;
    m_generationAvailable = false;
    m_generationHint.clear();
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;
    clearSceneItems();
    m_properties->clear();
    m_diagnostics->clear();
    setOperationStatus({});
    setLayoutStatus({});
    updateBannerAndButtons();
}

int BlueprintV2View::selectedSourceIndex() const
{
    const QVector<int> indices = selectedSourceIndices();
    return indices.size() == 1 ? indices.constFirst() : -1;
}

QVector<int> BlueprintV2View::selectedSourceIndices() const
{
    QVector<int> indices;
    for (QGraphicsItem *item : m_scene->selectedItems()) {
        if (item->data(0).isValid()) {
            indices.append(item->data(0).toInt());
        }
    }
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    return indices;
}

BlueprintV2Layout BlueprintV2View::exportLayout() const
{
    BlueprintV2Layout layout;
    const QJsonArray nodes = m_reply.value(QStringLiteral("nodes")).toArray();

    QHash<QString, int> idCounts;
    for (int i = 0; i < nodes.size(); ++i) {
        const QString id = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        if (!id.isEmpty()) {
            ++idCounts[id];
        }
    }

    // Only persist unique valid node IDs; ambiguous/duplicate IDs are omitted on disk.
    for (int i = 0; i < nodes.size(); ++i) {
        const QString id = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        if (!isValidPersistableId(id) || idCounts.value(id) != 1) {
            continue;
        }
        const QPointF pos = nodePosition(i);
        if (isFinitePoint(pos)) {
            layout.positions.insert(id, pos);
        }
    }

    const QPointF center = viewportCenter();
    layout.center = isFinitePoint(center) ? center : QPointF(0.0, 0.0);
    const double zoom = viewportZoom();
    layout.zoom = (std::isfinite(zoom) && zoom > 0.0) ? zoom : 1.0;
    return layout;
}

QPointF BlueprintV2View::nodePosition(int sourceIndex) const
{
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            if (node->sourceIndex() == sourceIndex) {
                return node->pos();
            }
        }
    }
    return m_sessionPositions.value(sourceIndex, QPointF(0.0, 0.0));
}

QPointF BlueprintV2View::viewportCenter() const
{
    if (!m_view || !m_view->viewport()) {
        return QPointF(0.0, 0.0);
    }
    const QRect vp = m_view->viewport()->rect();
    if (vp.width() <= 0 || vp.height() <= 0) {
        return (m_pendingViewportRestore && isFinitePoint(m_pendingViewportCenter))
                   ? m_pendingViewportCenter
                   : QPointF(0.0, 0.0);
    }
    return m_view->mapToScene(vp).boundingRect().center();
}

double BlueprintV2View::viewportZoom() const
{
    if (!m_view) {
        return 1.0;
    }
    const double scale = m_view->transform().m11();
    return (std::isfinite(scale) && scale > 0.0) ? scale : 1.0;
}

void BlueprintV2View::setViewportState(const QPointF &center, double zoom)
{
    if (!isFinitePoint(center) || !std::isfinite(zoom) || zoom <= 0.0) {
        return;
    }
    applyViewportTransform(center, clampRestoredZoom(zoom), /*markUserChanged=*/true);
}

void BlueprintV2View::fitView()
{
    applyFitToNodes(/*markUserChanged=*/true);
}

void BlueprintV2View::resetView()
{
    const QRectF bounds = nodesBoundingRect();
    const QPointF targetCenter = bounds.isNull() ? QPointF(0.0, 0.0) : bounds.center();
    applyViewportTransform(targetCenter, 1.0, /*markUserChanged=*/true);
}

void BlueprintV2View::selectAllNodes()
{
    for (QGraphicsItem *item : m_scene->items()) {
        if (item->data(0).isValid() && (item->flags() & QGraphicsItem::ItemIsSelectable)) {
            item->setSelected(true);
        }
    }
}

void BlueprintV2View::setGridSnapEnabled(bool enabled)
{
    if (m_gridSnapEnabled == enabled) {
        return;
    }
    m_gridSnapEnabled = enabled;
    if (m_gridSnapCheck && m_gridSnapCheck->isChecked() != enabled) {
        const QSignalBlocker blocked(m_gridSnapCheck);
        m_gridSnapCheck->setChecked(enabled);
    }
}

void BlueprintV2View::setLayoutModified(bool modified)
{
    if (m_layoutDirty == modified) {
        return;
    }
    m_layoutDirty = modified;
    updateBannerAndButtons();
}

void BlueprintV2View::setLayoutSaveState(bool enabled, bool modified, const QString &status)
{
    m_layoutSaveEnabled = enabled;
    m_layoutDirty = modified;
    setLayoutStatus(status);
    updateBannerAndButtons();
}

void BlueprintV2View::setEditState(bool writable, bool busy, const QString &reason)
{
    m_writable = writable;
    m_busy = busy;
    m_readOnlyReason = reason;
    updateBannerAndButtons();
}

void BlueprintV2View::setGenerationCapability(bool available, const QString &hint)
{
    if (m_generationAvailable == available && m_generationHint == hint) {
        return;
    }
    m_generationAvailable = available;
    m_generationHint = hint;
    updateBannerAndButtons();
}

void BlueprintV2View::setOperationStatus(const QString &text)
{
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());
}

void BlueprintV2View::setLayoutStatus(const QString &text)
{
    m_layoutStatus->setText(text);
    m_layoutStatus->setVisible(!text.isEmpty());
}

void BlueprintV2View::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        refreshPresentation();
    }
}

void BlueprintV2View::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (layout()) {
        layout()->activate();
    }
    if (m_pendingViewportRestore) {
        const QPointF center = m_pendingViewportCenter;
        const double zoom = m_pendingViewportZoom;
        m_pendingViewportRestore = false;
        applyViewportTransform(center, zoom, /*markUserChanged=*/false);
    } else if (m_needsInitialFit) {
        m_needsInitialFit = false;
        applyFitToNodes(/*markUserChanged=*/false);
    }
}

void BlueprintV2View::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // Preserve user pan/zoom and restored viewports across window/splitter resizes.
    // Only perform the deferred initial fit or saved-viewport alignment before any user interaction
    // when the widget first receives a real shown viewport size.
    if (isVisible()) {
        if (m_pendingViewportRestore) {
            const QPointF center = m_pendingViewportCenter;
            const double zoom = m_pendingViewportZoom;
            m_pendingViewportRestore = false;
            applyViewportTransform(center, zoom, /*markUserChanged=*/false);
        } else if (m_needsInitialFit) {
            m_needsInitialFit = false;
            applyFitToNodes(/*markUserChanged=*/false);
        }
    }
}

void BlueprintV2View::clearSceneItems()
{
    if (m_groupDrag) {
        m_groupDrag->reset();
    }
    m_suppressLayoutNotifications = true;
    const QSignalBlocker blocked(m_scene);
    for (QGraphicsItem *item : m_scene->items()) {
        if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
            node->clearEdges();
        }
    }
    m_scene->clear();
    m_suppressLayoutNotifications = false;
}

void BlueprintV2View::updateBannerAndButtons()
{
    QString bannerText;
    QString bannerTip;
    if (m_writable) {
        if (m_generationAvailable) {
            bannerText = tr("Blueprint v2 — Restricted editing · Qt runtime generation, build and export available");
            bannerTip = bannerText;
        } else {
            bannerText = tr("Blueprint v2 — Restricted editing · Generation, build and export unavailable");
            bannerTip = bannerText;
        }
    } else {
        if (m_generationAvailable) {
            bannerText = tr("Blueprint v2 — Read-only · Qt runtime generation available")
                         + (m_readOnlyReason.isEmpty() ? QString()
                                                       : QStringLiteral(" · ") + m_readOnlyReason);
            bannerTip = tr("Blueprint v2 — Read-only · Saving unavailable · Qt runtime generation, build and export available");
        } else {
            bannerText = tr("Blueprint v2 — Read-only")
                         + (m_readOnlyReason.isEmpty() ? QString()
                                                       : QStringLiteral(" · ") + m_readOnlyReason);
            bannerTip = tr("Blueprint v2 — Read-only · Generation, saving, build and export unavailable");
        }
    }
    if (!m_generationAvailable && !m_generationHint.isEmpty()) {
        bannerTip += QLatin1Char('\n') + m_generationHint;
    }
    m_banner->setText(bannerText);
    m_banner->setToolTip(bannerTip);
    m_editButton->setText(tr("Edit v2 values…"));
    m_editButton->setEnabled(m_writable && !m_busy);

    m_gridSnapCheck->setText(tr("Snap to grid"));
    m_gridSnapCheck->setToolTip(
        tr("Snap dragged nodes to the %1 px grid").arg(static_cast<int>(GridStep)));

    m_saveLayoutButton->setText(m_layoutDirty ? tr("Save layout *") : tr("Save layout"));
    m_saveLayoutButton->setEnabled(m_layoutSaveEnabled && !m_busy);
    m_saveLayoutButton->setToolTip(
        m_layoutSaveEnabled
            ? tr("Save external Blueprint v2 node positions and viewport (does not modify blueprint.json)")
            : tr("Layout saving is disabled until the Blueprint v2 project is reopened"));
}

void BlueprintV2View::showSelection()
{
    const QJsonArray nodes = m_reply.value(QStringLiteral("nodes")).toArray();
    const QVector<int> indices = selectedSourceIndices();
    if (indices.size() == 1) {
        const int index = indices.constFirst();
        if (index >= 0 && index < nodes.size()) {
            m_properties->setPlainText(
                tr("Node source index: %1\nRead-only snapshot\n").arg(index)
                + QString::fromUtf8(QJsonDocument(nodes.at(index).toObject()).toJson(QJsonDocument::Indented)));
            emit selectionChanged();
            return;
        }
    }
    if (indices.size() > 1) {
        QStringList formatted;
        formatted.reserve(indices.size());
        for (int index : indices) {
            formatted.append(QStringLiteral("#%1").arg(index));
        }
        m_properties->setPlainText(
            tr("%1 nodes selected (source indices: %2).\nSelect a single node to inspect its full properties and port snapshot.")
                .arg(indices.size())
                .arg(formatted.join(QStringLiteral(", "))));
        emit selectionChanged();
        return;
    }
    m_properties->setPlainText(tr("Select a node to inspect its full properties and port snapshot."));
    emit selectionChanged();
}

QRectF BlueprintV2View::nodesBoundingRect() const
{
    QRectF bounds;
    for (QGraphicsItem *item : m_scene->items()) {
        if (dynamic_cast<V2NodeItem *>(item)) {
            bounds = bounds.isNull() ? item->sceneBoundingRect()
                                     : bounds.united(item->sceneBoundingRect());
        }
    }
    return bounds;
}

void BlueprintV2View::expandSceneRect(const QPointF *extraPoint, double zoomHint)
{
    QRectF bounds = nodesBoundingRect();
    if (bounds.isNull()) {
        bounds = QRectF(0.0, 0.0, 1.0, 1.0);
    }

    const double currentZoom = (zoomHint > 0.0 && std::isfinite(zoomHint)) ? zoomHint : viewportZoom();
    const qreal effectiveZoom = std::max<qreal>(currentZoom, MinRestoreZoom);
    QSizeF vpSize(1200.0, 800.0);
    if (m_view && m_view->viewport()) {
        const QSize actual = m_view->viewport()->size();
        vpSize.setWidth(std::max<qreal>(actual.width(), 1200.0));
        vpSize.setHeight(std::max<qreal>(actual.height(), 800.0));
    }
    // Guarantee centerOn() has at least half the viewport's scene extent on all four sides
    // at the requested zoom so scrollbars never clamp or recenter away from the target.
    const qreal halfSceneW = vpSize.width() / (2.0 * effectiveZoom) + 512.0;
    const qreal halfSceneH = vpSize.height() / (2.0 * effectiveZoom) + 512.0;
    const qreal padX = std::max(ScenePadding, halfSceneW);
    const qreal padY = std::max(ScenePadding, halfSceneH);

    QRectF padded = bounds.adjusted(-padX, -padY, padX, padY);
    if (extraPoint && isFinitePoint(*extraPoint)) {
        const QRectF centerRoom(extraPoint->x() - halfSceneW,
                                extraPoint->y() - halfSceneH,
                                halfSceneW * 2.0,
                                halfSceneH * 2.0);
        padded = padded.united(centerRoom);
    }
    const QRectF current = m_scene->sceneRect();
    m_scene->setSceneRect(current.isNull() ? padded : current.united(padded));
}

void BlueprintV2View::applyFitToNodes(bool markUserChanged)
{
    const QRectF bounds = nodesBoundingRect();
    if (bounds.isNull()) {
        return;
    }
    m_suppressLayoutNotifications = true;
    m_view->fitInView(bounds.adjusted(-40.0, -40.0, 40.0, 40.0), Qt::KeepAspectRatio);
    const qreal zoom = m_view->transform().m11();
    if (zoom > 0.0 && std::isfinite(zoom)) {
        const qreal clamped = clampInteractiveZoom(zoom);
        const QPointF fitCenter = bounds.center();
        expandSceneRect(&fitCenter, clamped);
        if (!qFuzzyCompare(clamped, zoom)) {
            m_view->setTransform(QTransform::fromScale(clamped, clamped));
        }
        m_view->centerOn(fitCenter);
    }
    m_suppressLayoutNotifications = false;
    if (markUserChanged) {
        handleUserViewportChanged();
    }
}

void BlueprintV2View::applyViewportTransform(const QPointF &center, double zoom, bool markUserChanged)
{
    if (!isFinitePoint(center) || !std::isfinite(zoom) || zoom <= 0.0) {
        return;
    }
    m_suppressLayoutNotifications = true;
    expandSceneRect(&center, zoom);
    m_view->setTransform(QTransform::fromScale(zoom, zoom));
    m_view->centerOn(center);
    m_suppressLayoutNotifications = false;
    if (markUserChanged) {
        handleUserViewportChanged();
    }
}

void BlueprintV2View::handleNodeMoved(int sourceIndex, const QPointF &position)
{
    if (!isFinitePoint(position)) {
        return;
    }
    m_sessionPositions.insert(sourceIndex, position);
    if (m_suppressLayoutNotifications) {
        return;
    }
    expandSceneRect(&position);
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;
    m_layoutDirty = true;
    updateBannerAndButtons();
    emit layoutChanged();
}

void BlueprintV2View::handleUserViewportChanged()
{
    if (m_suppressLayoutNotifications || !m_hasDocument) {
        return;
    }
    m_needsInitialFit = false;
    m_pendingViewportRestore = false;
    m_layoutDirty = true;
    updateBannerAndButtons();
    emit layoutChanged();
}

void BlueprintV2View::showCanvasContextMenu(const QPoint &globalPos)
{
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("v2CanvasContextMenu"));

    QAction *fit = menu.addAction(tr("Fit View"));
    fit->setObjectName(QStringLiteral("v2FitViewAction"));
    QAction *reset = menu.addAction(tr("Reset View"));
    reset->setObjectName(QStringLiteral("v2ResetViewAction"));
    QAction *selectAll = menu.addAction(tr("Select All"));
    selectAll->setObjectName(QStringLiteral("v2SelectAllAction"));

    menu.addSeparator();

    QAction *snap = menu.addAction(tr("Snap to grid"));
    snap->setObjectName(QStringLiteral("v2GridSnapAction"));
    snap->setCheckable(true);
    snap->setChecked(m_gridSnapEnabled);

    QAction *saveLayout = menu.addAction(tr("Save layout"));
    saveLayout->setObjectName(QStringLiteral("v2SaveLayoutAction"));
    saveLayout->setEnabled(m_layoutSaveEnabled && !m_busy);

    const QAction *chosen = menu.exec(globalPos);
    if (chosen == fit) {
        fitView();
    } else if (chosen == reset) {
        resetView();
    } else if (chosen == selectAll) {
        selectAllNodes();
    } else if (chosen == snap) {
        setGridSnapEnabled(snap->isChecked());
    } else if (chosen == saveLayout) {
        emit saveLayoutRequested();
    }
}

void BlueprintV2View::rebuildScene(bool preservePositions,
                                   bool preserveSelection,
                                   bool preserveViewport,
                                   const BlueprintV2Layout *savedLayout)
{
    QSet<int> preservedSelection;
    if (preserveSelection) {
        for (int index : selectedSourceIndices()) {
            preservedSelection.insert(index);
        }
    }

    const QRectF preservedSceneRect = m_scene->sceneRect();
    const QTransform preservedTransform = m_view->transform();
    const int preservedHScroll = m_view->horizontalScrollBar()->value();
    const int preservedVScroll = m_view->verticalScrollBar()->value();
    const bool preservedPendingRestore = preserveViewport && m_pendingViewportRestore;
    const bool preservedNeedsInitialFit = preserveViewport && m_needsInitialFit;
    QPointF preservedCenter;
    double preservedZoom = 1.0;
    if (preserveViewport) {
        preservedCenter = viewportCenter();
        preservedZoom = viewportZoom();
    }

    if (preservePositions) {
        for (QGraphicsItem *item : m_scene->items()) {
            if (auto *node = dynamic_cast<V2NodeItem *>(item)) {
                m_sessionPositions.insert(node->sourceIndex(), node->pos());
            }
        }
    }

    clearSceneItems();
    if (!preserveViewport) {
        m_scene->setSceneRect(QRectF());
    }

    const auto &colors = EditorTheme::colors();
    m_scene->setBackgroundBrush(colors.canvas);
    updateBannerAndButtons();

    const QJsonArray nodes = m_reply.value(QStringLiteral("nodes")).toArray();

    QHash<QString, int> idCounts;
    for (int i = 0; i < nodes.size(); ++i) {
        const QString nodeId = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        if (!nodeId.isEmpty()) {
            ++idCounts[nodeId];
        }
    }

    // Compute deterministic grid-aligned default positions for every node.
    QVector<QPointF> defaultPositions(nodes.size());
    qreal rowY = 0.0;
    qreal rowHeight = 0.0;
    for (int i = 0; i < nodes.size(); ++i) {
        if (i > 0 && i % 2 == 0) {
            rowY = snapCoord(rowY + rowHeight + DefaultVerticalGap);
            rowHeight = 0.0;
        }
        const QJsonObject node = nodes.at(i).toObject();
        const QJsonArray ports = node.value(QStringLiteral("data")).toObject().value(QStringLiteral("ports")).toArray();
        const qreal cardHeight = PortBaseY + ports.size() * PortRowPitch;
        defaultPositions[i] = QPointF((i % 2) * DefaultHorizontalPitch, rowY);
        rowHeight = std::max(rowHeight, cardHeight);
    }

    // Resolve each node's target position (preserved session position, restored unique ID, or default).
    QVector<QPointF> resolvedPositions(nodes.size());
    QVector<bool> hasFixedPosition(nodes.size(), false);
    for (int i = 0; i < nodes.size(); ++i) {
        const QString nodeId = nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString();
        const bool uniqueId = !nodeId.isEmpty() && idCounts.value(nodeId) == 1;
        if (preservePositions && m_sessionPositions.contains(i) && isFinitePoint(m_sessionPositions.value(i))) {
            resolvedPositions[i] = m_sessionPositions.value(i);
            hasFixedPosition[i] = true;
        } else if (!preservePositions && savedLayout && uniqueId && savedLayout->positions.contains(nodeId)) {
            const QPointF restored = savedLayout->positions.value(nodeId);
            if (isFinitePoint(restored)) {
                resolvedPositions[i] = restored;
                hasFixedPosition[i] = true;
            }
        }
    }

    // Assign default positions for unplaced / duplicate-ID nodes, nudging if directly colliding.
    QVector<QPointF> placedSoFar;
    for (int i = 0; i < nodes.size(); ++i) {
        if (hasFixedPosition[i]) {
            placedSoFar.append(resolvedPositions[i]);
        }
    }
    for (int i = 0; i < nodes.size(); ++i) {
        if (hasFixedPosition[i]) {
            continue;
        }
        QPointF candidate = defaultPositions[i];
        for (int attempt = 0; attempt < 32; ++attempt) {
            bool overlaps = false;
            for (const QPointF &other : placedSoFar) {
                if (QLineF(candidate, other).length() < 16.0) {
                    overlaps = true;
                    break;
                }
            }
            if (!overlaps) {
                break;
            }
            candidate.ry() += GridStep * 2.0;
        }
        resolvedPositions[i] = candidate;
        placedSoFar.append(candidate);
    }

    m_suppressLayoutNotifications = true;
    QSignalBlocker blocked(m_scene);

    QVector<V2NodeItem *> items;
    items.reserve(nodes.size());
    for (int i = 0; i < nodes.size(); ++i) {
        const QJsonObject node = nodes.at(i).toObject();
        const QString nodeId = node.value(QStringLiteral("nodeId")).toString();
        const bool known = node.value(QStringLiteral("kind")).toString() == QStringLiteral("known");
        const bool duplicateId = !nodeId.isEmpty() && idCounts.value(nodeId) > 1;
        const QJsonObject data = node.value(QStringLiteral("data")).toObject();
        const QJsonArray ports = data.value(QStringLiteral("ports")).toArray();

        QString text = tr("#%1 · %2 · %3")
                           .arg(i)
                           .arg(nodeId, known ? tr("KnownNode") : tr("UnknownNode"));
        text += QLatin1Char('\n')
                + node.value(QStringLiteral("title")).toString(node.value(QStringLiteral("typeId")).toString())
                + QLatin1Char('\n')
                + node.value(QStringLiteral("unitId")).toString()
                + QStringLiteral(" · ")
                + node.value(QStringLiteral("nodeDefinitionVersion")).toString();

        QVector<V2NodeItem::PortVisual> portVisuals;
        portVisuals.reserve(ports.size());
        for (int p = 0; p < ports.size(); ++p) {
            const QJsonObject port = ports.at(p).toObject();
            const QString direction = port.value(QStringLiteral("direction")).toString();
            text += QLatin1Char('\n') + direction + QStringLiteral(" · ")
                    + port.value(QStringLiteral("id")).toString() + QStringLiteral(" · ")
                    + port.value(QStringLiteral("name")).toString() + QStringLiteral("\n  ")
                    + port.value(QStringLiteral("kind")).toString() + QStringLiteral(" · ")
                    + port.value(QStringLiteral("typeId")).toString();
            portVisuals.append({direction == QStringLiteral("out"), PortBaseY + p * PortRowPitch});
        }

        const QRectF cardRect(0.0, 0.0, NodeWidth, PortBaseY + ports.size() * PortRowPitch);
        auto *item = new V2NodeItem(
            i,
            known,
            duplicateId,
            cardRect,
            text,
            std::move(portVisuals),
            m_groupDrag,
            [this] { return m_gridSnapEnabled; },
            [this](int sourceIndex, const QPointF &position) { handleNodeMoved(sourceIndex, position); });
        m_scene->addItem(item);
        item->setPosSuppressed(resolvedPositions[i]);
        m_sessionPositions.insert(i, resolvedPositions[i]);
        if (preservedSelection.contains(i)) {
            item->setSelected(true);
        }
        items.append(item);
    }

    QStringList relationships;
    const auto resolveEndpoint = [&](const QJsonObject &ep, int &nodeIndex, int &portIndex) -> bool {
        int foundIndex = -1;
        for (int i = 0; i < nodes.size(); ++i) {
            const QJsonObject n = nodes.at(i).toObject();
            if (n.value(QStringLiteral("nodeId")) == ep.value(QStringLiteral("nodeId"))) {
                if (foundIndex != -1) {
                    return false;
                }
                foundIndex = i;
            }
        }
        if (foundIndex < 0) {
            return false;
        }
        const QJsonObject n = nodes.at(foundIndex).toObject();
        if (ep.contains(QStringLiteral("unitId"))
            && ep.value(QStringLiteral("unitId")) != n.value(QStringLiteral("unitId"))) {
            return false;
        }
        const QJsonArray ports = n.value(QStringLiteral("data")).toObject().value(QStringLiteral("ports")).toArray();
        int count = 0;
        int matchedPort = 0;
        for (int p = 0; p < ports.size(); ++p) {
            if (ports.at(p).toObject().value(QStringLiteral("id")) == ep.value(QStringLiteral("portId"))) {
                ++count;
                matchedPort = p;
            }
        }
        if (count != 1) {
            return false;
        }
        nodeIndex = foundIndex;
        portIndex = matchedPort;
        return true;
    };

    const QJsonObject document = m_reply.value(QStringLiteral("document")).toObject();
    for (const char *collection : {"edges", "channels"}) {
        const QString collectionName = QString::fromLatin1(collection);
        const bool isChannel = collectionName == QStringLiteral("channels");
        for (const QJsonValue &value : document.value(collectionName).toArray()) {
            const QJsonObject relation = value.toObject();
            int sourceNodeIdx = -1;
            int sourcePortIdx = -1;
            int targetNodeIdx = -1;
            int targetPortIdx = -1;
            const bool resolved = resolveEndpoint(relation.value(QStringLiteral("source")).toObject(),
                                                  sourceNodeIdx, sourcePortIdx)
                                  && resolveEndpoint(relation.value(QStringLiteral("target")).toObject(),
                                                     targetNodeIdx, targetPortIdx);
            const QString label = (isChannel ? tr("Declared channel (metadata only)") : tr("Edge"))
                                  + QStringLiteral(" · ")
                                  + relation.value(QStringLiteral("id")).toString();
            relationships << label
                                 + (resolved ? tr(" — displayed")
                                             : tr(" — unresolved: ambiguous or missing node/port endpoint"));
            relationships << QString::fromUtf8(QJsonDocument(relation).toJson(QJsonDocument::Indented));
            if (resolved) {
                auto *edge = new V2EdgeItem(items[sourceNodeIdx], sourcePortIdx,
                                            items[targetNodeIdx], targetPortIdx,
                                            isChannel, label);
                m_scene->addItem(edge);
                items[sourceNodeIdx]->addEdge(edge);
                if (targetNodeIdx != sourceNodeIdx) {
                    items[targetNodeIdx]->addEdge(edge);
                }
            }
        }
    }

    QString diagnostics = tr("Diagnostics") + QLatin1Char('\n');
    const QJsonArray ds = m_reply.value(QStringLiteral("diagnostics")).toArray();
    if (ds.isEmpty()) {
        diagnostics += tr("No diagnostics.") + QLatin1Char('\n');
    }
    for (const QJsonValue &value : ds) {
        diagnostics += QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Indented));
    }
    diagnostics += QLatin1Char('\n') + tr("Relationships") + QLatin1Char('\n')
                   + relationships.join(QLatin1Char('\n'));
    m_diagnostics->setPlainText(diagnostics);

    // The view must receive sceneRectChanged before centering on the saved viewport.
    blocked.unblock();
    expandSceneRect(preserveViewport ? &preservedCenter : nullptr,
                    preserveViewport ? preservedZoom : 0.0);
    m_suppressLayoutNotifications = false;

    showSelection();

    if (preserveViewport) {
        m_pendingViewportRestore = preservedPendingRestore;
        m_needsInitialFit = preservedNeedsInitialFit;
        if (!preservedPendingRestore) {
            if (m_scene->sceneRect() == preservedSceneRect) {
                m_suppressLayoutNotifications = true;
                m_view->setTransform(preservedTransform);
                m_view->horizontalScrollBar()->setValue(preservedHScroll);
                m_view->verticalScrollBar()->setValue(preservedVScroll);
                m_suppressLayoutNotifications = false;
            } else {
                applyViewportTransform(preservedCenter, preservedZoom, /*markUserChanged=*/false);
            }
        }
    } else if (savedLayout && isFinitePoint(savedLayout->center)
               && std::isfinite(savedLayout->zoom) && savedLayout->zoom > 0.0) {
        const double zoom = clampRestoredZoom(savedLayout->zoom);
        applyViewportTransform(savedLayout->center, zoom, /*markUserChanged=*/false);
        if (!isVisible()) {
            m_pendingViewportRestore = true;
            m_pendingViewportCenter = savedLayout->center;
            m_pendingViewportZoom = zoom;
        }
    } else {
        applyFitToNodes(/*markUserChanged=*/false);
        if (!isVisible()) {
            m_needsInitialFit = true;
        }
    }
}
