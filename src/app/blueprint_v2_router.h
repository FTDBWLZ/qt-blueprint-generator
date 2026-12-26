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

// Build once per routing pass. Indices are in document order, so even
// overlapping cards retain distinct identities. A free endpoint uses -1.
class CardIndex
{
public:
    CardIndex() = default;
    explicit CardIndex(QVector<QRectF> cards);

    bool intersects(const QRectF &area) const;
    QVector<QPointF> route(Request request, int source, int target) const;

private:
    template<typename Match>
    bool anyIn(const QRectF &area, Match match) const;

    QVector<QRectF> m_cards;
    QVector<int> m_byTop;
    qreal m_maxHeight = 0;
};

} // namespace BlueprintV2Router
