#pragma once

#include <QHash>
#include <QJsonObject>
#include <QPointF>
#include <QVector>
#include <QWidget>
#include <memory>

#include "app/blueprint_v2_layout.h"

class QCheckBox;
class QGraphicsScene;
class QGraphicsView;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QResizeEvent;
class QShowEvent;
struct BlueprintV2GroupDragState;

class BlueprintV2View final : public QWidget {
    Q_OBJECT
public:
    static constexpr qreal GridStep = 24.0;
    static constexpr qreal MinZoom = 0.25;
    static constexpr qreal MaxZoom = 3.0;

    explicit BlueprintV2View(QWidget *parent = nullptr);
    ~BlueprintV2View() override;

    // Loads a newly opened or explicitly reloaded v2 document and resets session layout state.
    // When savedLayout is non-null, unique node IDs restore their saved positions (duplicate or
    // empty IDs are never populated from savedLayout) and viewport restores center/zoom.
    void openDocument(const QJsonObject &reply, const BlueprintV2Layout *savedLayout = nullptr);

    // Refreshes the active document in-place (e.g. after B2 preview or verified save),
    // preserving per-sourceIndex positions, multi-selection, and viewport state.
    void setReply(const QJsonObject &reply);

    // Refreshes visuals for theme or language changes without losing positions, selection, or viewport.
    void refreshPresentation();

    // Clears the current document and session layout state (e.g. when exiting v2 mode).
    void clearDocument();

    QGraphicsView *graphicsView() const { return m_view; }
    int selectedSourceIndex() const;
    QVector<int> selectedSourceIndices() const;

    // Layout and viewport inspection / controls.
    BlueprintV2Layout exportLayout() const;
    QPointF nodePosition(int sourceIndex) const;
    QPointF viewportCenter() const;
    double viewportZoom() const;
    void setViewportState(const QPointF &center, double zoom);
    void fitView();
    void resetView();
    void selectAllNodes();

    bool isGridSnapEnabled() const { return m_gridSnapEnabled; }
    void setGridSnapEnabled(bool enabled);
    qreal gridStep() const { return GridStep; }

    bool isLayoutModified() const { return m_layoutDirty; }
    void setLayoutModified(bool modified);
    void setLayoutSaveState(bool enabled, bool modified, const QString &status = {});

    void setEditState(bool writable, bool busy, const QString &reason = {});
    void setGenerationCapability(bool available, const QString &hint = {});
    void setOperationStatus(const QString &text);
    void setLayoutStatus(const QString &text);

signals:
    void editRequested();
    void saveLayoutRequested();
    void layoutChanged();
    void selectionChanged();

protected:
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void rebuildScene(bool preservePositions, bool preserveSelection, bool preserveViewport,
                      const BlueprintV2Layout *savedLayout);
    void clearSceneItems();
    void showSelection();
    void updateBannerAndButtons();
    void expandSceneRect(const QPointF *extraPoint = nullptr, double zoomHint = 0.0);
    QRectF nodesBoundingRect() const;
    void applyFitToNodes(bool markUserChanged);
    void applyViewportTransform(const QPointF &center, double zoom, bool markUserChanged);
    void handleNodeMoved(int sourceIndex, const QPointF &position);
    void handleUserViewportChanged();
    void showCanvasContextMenu(const QPoint &globalPos);

    std::shared_ptr<BlueprintV2GroupDragState> m_groupDrag;

    QJsonObject m_reply;
    bool m_hasDocument = false;

    QGraphicsScene *m_scene = nullptr;
    QGraphicsView *m_view = nullptr;
    QPlainTextEdit *m_properties = nullptr;
    QPlainTextEdit *m_diagnostics = nullptr;
    QLabel *m_banner = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_layoutStatus = nullptr;
    QPushButton *m_editButton = nullptr;
    QPushButton *m_saveLayoutButton = nullptr;
    QCheckBox *m_gridSnapCheck = nullptr;

    QHash<int, QPointF> m_sessionPositions;
    bool m_writable = false;
    bool m_busy = false;
    QString m_readOnlyReason;
    bool m_generationAvailable = false;
    QString m_generationHint;

    bool m_layoutSaveEnabled = false;
    bool m_layoutDirty = false;
    bool m_gridSnapEnabled = false;
    bool m_suppressLayoutNotifications = false;

    bool m_needsInitialFit = false;
    bool m_pendingViewportRestore = false;
    QPointF m_pendingViewportCenter;
    double m_pendingViewportZoom = 1.0;
};
