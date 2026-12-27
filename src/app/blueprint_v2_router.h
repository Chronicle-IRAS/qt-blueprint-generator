#pragma once

#include <QLineF>
#include <QRectF>
#include <QVector>

namespace BlueprintV2Router {

// Scene coordinates. The output faces right and the input faces left.
// A null card denotes the free end of a drag preview.
struct Port {
    QPointF anchor;
    QRectF card;
    int index = 0;
    int count = 1;
};

struct Request {
    Port output;
    Port input;
    QVector<QRectF> obstacles; // Excludes the endpoint cards.
    QVector<QLineF> occupied; // Interior horizontal and vertical segments of earlier wires.
    qreal clearance = 16;
};

// Empty when no path can leave and enter the specified ports.
QVector<QPointF> route(const Request &request);

} // namespace BlueprintV2Router
