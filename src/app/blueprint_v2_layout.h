#pragma once

#include <QByteArray>
#include <QHash>
#include <QPointF>
#include <QSet>
#include <QString>

// P1.2E — Blueprint v2 view-layout persistence.
//
// BlueprintV2Layout is pure view state (node positions, viewport center and
// zoom). It is stored OUTSIDE the blueprint project, under
// QStandardPaths::AppLocalDataLocation, keyed by the canonical blueprint
// pathname, so saving a layout never touches semantic blueprint bytes.
//
// Positions are keyed by unique node ID only. Nodes whose IDs are duplicated
// inside a blueprint are moved independently in-session via sourceIndex and
// must not be persisted: callers only place unique IDs into `positions`, and
// the store omits ambiguous (duplicated) IDs when it reads a file.
//
// On-disk filename scheme (stable, so tests and tooling can locate a layout):
//   <AppLocalDataLocation>/blueprint-v2-layouts/<sha256-hex-lower>.json
// where <sha256-hex-lower> is the lowercase hex SHA-256 of the UTF-8 bytes of
// the canonical key: the resolved real pathname of the blueprint (symlinks,
// junctions and case aliases collapse to one identity), case-folded
// (QString::toCaseFolded) on Windows only. Existing paths resolve via
// QFileInfo::canonicalFilePath(); non-existent leaves resolve through their
// deepest existing ancestor.
//
// On-disk document:
//   { "schemaVersion": 1,
//     "center":    { "x": double, "y": double },
//     "zoom":      double,
//     "positions": [ { "id": string, "x": double, "y": double }, ... ] }
// `positions` is sorted by `id` so serialized bytes are deterministic.

struct BlueprintV2Layout
{
    QHash<QString, QPointF> positions;
    QPointF center;
    double zoom = 1.0;
};

class BlueprintV2LayoutStore
{
public:
    // The external layout file path for `blueprintFile`, using the same
    // canonical pathname calculation as open()/save(). Pure and side-effect
    // free; no file is read or written.
    static QString pathForBlueprint(const QString &blueprintFile);

    // Establishes the layout identity/baseline for `blueprintFile`. Resets the
    // store state and `layout` to the identity baseline first. On success
    // returns true and sets `found` to whether a stored layout exists; on
    // invalid/corrupt/unreadable storage returns false and leaves the store
    // closed, so save() stays disabled until a later successful open().
    bool open(const QString &blueprintFile, BlueprintV2Layout &layout, bool &found, QString &error);

    // Atomically persists `layout` for the blueprint most recently opened. The
    // on-disk state must still match the open() baseline (compare-and-swap) and
    // a cooperating writer lock must be obtainable; any external create/edit/
    // delete since open() or any write failure closes the store again.
    // Until a draft deletion is committed, keep that node's last saved position.
    bool save(BlueprintV2Layout layout, QString &error, const QSet<QString> &pendingDeletions = {},
              const QSet<QString> &movedBeforeDeletion = {});
    bool hasRetainedPositions() const { return !m_retainedPositions.isEmpty(); }
    bool restoredPositionChanged(const BlueprintV2Layout &visible) const;
    bool commitDeletions(const QSet<QString> &deleted, QString &error);

private:
    QString m_layoutPath;
    QString m_layoutDir;
    QString m_canonicalBlueprint;
    bool m_opened = false;
    bool m_baselineExists = false;
    QByteArray m_baseline;
    QSet<QString> m_retainedPositions;
};
