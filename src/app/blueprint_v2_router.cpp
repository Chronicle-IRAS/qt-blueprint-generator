#include "blueprint_v2_router.h"

#include <QHash>

#include <algorithm>
#include <cmath>
#include <queue>

namespace BlueprintV2Router {
namespace {

using Path = QVector<QPointF>;
using Cards = QVector<QRectF>;

bool clear(QPointF a, QPointF b, const Cards &cards)
{
    const auto box = QRectF(a, b).normalized();
    for (const auto &card : cards) {
        if (box.left() < card.right() && box.right() > card.left()
            && box.top() < card.bottom() && box.bottom() > card.top())
            return false;
    }
    return true;
}

Path simplified(const Path &points)
{
    Path result;
    for (auto point : points) {
        if (!result.isEmpty() && result.last() == point) continue;
        if (result.size() >= 2) {
            const auto a = result[result.size() - 2];
            const auto b = result.last();
            if ((a.x() == b.x() && b.x() == point.x())
                || (a.y() == b.y() && b.y() == point.y()))
                result.removeLast();
        }
        result << point;
    }
    return result;
}

// First try an unbroken horizontal channel between rows. Reserve a pitch
// between siblings and previously laid wires, including fan-out.
Path betweenRows(const Request &r, QPointF start, QPointF end, const Cards &cards)
{
    const auto &out = r.output;
    const auto &in = r.input;
    const bool down = out.anchor.y() < in.anchor.y();
    const qreal top = down ? out.card.bottom() : in.card.bottom();
    const qreal bottom = down ? in.card.top() : out.card.top();
    constexpr qreal pitch = 20;
    if (bottom - top < 2 * pitch) return {};
    const qreal preferred = top + (bottom - top) * (out.count - out.index) / (out.count + 1);
    const qreal x = start.x() + 12 * (down ? out.count - 1 - out.index : out.index);
    const qreal z = end.x() - 12 * (down ? in.index : in.count - 1 - in.index);
    QVector<qreal> candidates{std::clamp(preferred, top + pitch, bottom - pitch)};
    for (const auto &card : r.obstacles)
        candidates << card.bottom() + pitch << card.top() - pitch;
    for (const auto &line : r.occupied)
        candidates << line.y1() + pitch << line.y1() - pitch;
    std::sort(candidates.begin(), candidates.end(), [preferred](qreal a, qreal b) {
        const auto d = std::abs(a - preferred) - std::abs(b - preferred);
        return d == 0 ? a > b : d < 0;
    });
    for (qreal y : candidates) {
        if (y < top + pitch || y > bottom - pitch) continue;
        if (std::any_of(r.occupied.begin(), r.occupied.end(), [&](QLineF line) {
                return std::abs(line.y1() - y) < pitch && std::min(x, z) < std::max(line.x1(), line.x2())
                       && std::max(x, z) > std::min(line.x1(), line.x2());
            })) continue;
        const Path path{start, {x, start.y()}, {x, y}, {z, y}, {z, end.y()}, end};
        bool ok = true;
        for (int i = 1; i < path.size() && ok; ++i)
            ok = clear(path[i - 1], path[i], cards);
        if (ok) return path;
    }
    return {};
}

// Sparse A* on the rectilinear grid formed by the inflated card sides.
// Only visited intersections need storage. The incoming axis is part of
// each state so the bend penalty also favours simpler paths at equal length.
Path detour(QPointF start, QPointF end, const Cards &cards)
{
    QVector<qreal> xs{start.x(), end.x()}, ys{start.y(), end.y()};
    for (const auto &card : cards) {
        xs << card.left() << card.right();
        ys << card.top() << card.bottom();
    }
    for (auto *axis : {&xs, &ys}) {
        std::sort(axis->begin(), axis->end());
        axis->erase(std::unique(axis->begin(), axis->end()), axis->end());
    }
    using Id = qsizetype;
    const auto encode = [&](Id x, Id y, bool vertical) { return (y * xs.size() + x) * 2 + vertical; };
    const auto point = [&](Id id) { return QPointF(xs[id / 2 % xs.size()], ys[id / 2 / xs.size()]); };
    struct Visit {
        qreal cost;
        Id previous;
    };
    using Entry = std::pair<qreal, Id>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
    QHash<Id, Visit> visited;
    const Id initial = encode(xs.indexOf(start.x()), ys.indexOf(start.y()), false);
    visited.insert(initial, {0, -1});
    queue.emplace((start - end).manhattanLength(), initial);
    while (!queue.empty()) {
        const auto [estimate, id] = queue.top();
        queue.pop();
        const QPointF a = point(id);
        if (a == end) {
            Path result;
            for (Id i = id; i >= 0; i = visited.value(i).previous)
                result.prepend(point(i));
            return result;
        }
        const qreal cost = visited.value(id).cost;
        if (estimate > cost + (a - end).manhattanLength()) continue;
        for (auto step : {QPoint(1, 0), QPoint(-1, 0), QPoint(0, 1), QPoint(0, -1)}) {
            const Id x = id / 2 % xs.size() + step.x();
            const Id y = id / 2 / xs.size() + step.y();
            if (x < 0 || y < 0 || x >= xs.size() || y >= ys.size()) continue;
            const Id next = encode(x, y, step.y() != 0);
            const QPointF b = point(next);
            const qreal distance = cost + (b - a).manhattanLength() + (id % 2 != next % 2 ? 24 : 0);
            if (visited.contains(next) && visited.value(next).cost <= distance) continue;
            if (!clear(a, b, cards)) continue;
            visited.insert(next, {distance, id});
            queue.emplace(distance + (b - end).manhattanLength(), next);
        }
    }
    return {};
}

Path tryRoute(const Request &r, qreal margin)
{
    const auto a = r.output.anchor;
    const auto b = r.input.anchor;
    const QPointF start(a.x() + margin, a.y());
    const QPointF end = r.input.card.isNull() ? b : QPointF(b.x() - margin, b.y());
    Cards cards;
    for (const auto &card : r.obstacles)
        cards << card.adjusted(-margin, -margin, margin, margin);
    if (!clear(a, start, cards) || !clear(end, b, cards)) return {};
    const auto source = r.output.card.adjusted(-margin, -margin, margin, margin);
    const auto target = r.input.card.adjusted(-margin, -margin, margin, margin);
    if (!clear(end, b, {source})) return {};
    cards << source;
    if (!r.input.card.isNull() && r.input.card != r.output.card) {
        if (!clear(a, start, {target})) return {};
        cards << target;
    }

    if (start.x() <= end.x()) {
        const qreal mid = (start.x() + end.x()) / 2;
        const QPointF p(mid, a.y()), q(mid, b.y());
        if (clear(start, p, cards) && clear(p, q, cards) && clear(q, end, cards))
            return simplified({a, p, q, b});
    }
    Path path;
    if (!r.input.card.isNull())
        path = betweenRows(r, start, end, cards);
    if (path.isEmpty()) path = detour(start, end, cards);
    if (path.isEmpty()) return {};
    path.prepend(a);
    path.append(b);
    return simplified(path);
}

} // namespace

Path route(const Request &r)
{
    // Reduce preferred clearance in tight passages, never cross a card.
    for (qreal margin : {r.clearance, r.clearance / 2, qreal(2), qreal(0.01)}) {
        auto path = tryRoute(r, margin);
        if (!path.isEmpty()) return path;
    }
    return {};
}

} // namespace BlueprintV2Router
