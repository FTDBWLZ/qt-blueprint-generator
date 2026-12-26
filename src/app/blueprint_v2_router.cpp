#include "blueprint_v2_router.h"

#include <QHash>

#include <algorithm>
#include <cmath>
#include <queue>
#include <utility>

namespace BlueprintV2Router {
namespace {

using Path = QVector<QPointF>;
using Cards = QVector<QRectF>;
constexpr qreal LanePitch = 12; // Width of the edge hit area.
constexpr qreal MinLanePitch = 6;

bool clear(QPointF a, QPointF b, const Cards &cards)
{
    // Compare endpoints directly. Reconstructing a boundary as origin + size
    // can round a segment on the card perimeter into the card.
    const qreal left = std::min(a.x(), b.x()), right = std::max(a.x(), b.x());
    const qreal top = std::min(a.y(), b.y()), bottom = std::max(a.y(), b.y());
    for (const auto &card : cards) {
        if (left < card.right() && right > card.left()
            && top < card.bottom() && bottom > card.top())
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
    const qreal x = start.x() + LanePitch * (down ? out.count - 1 - out.index : out.index);
    const qreal z = end.x() - LanePitch * (down ? in.index : in.count - 1 - in.index);
    QVector<qreal> candidates{std::clamp(preferred, top + pitch, bottom - pitch)};
    const auto offer = [&](qreal y) {
        if (y >= top + pitch && y <= bottom - pitch) candidates.append(y);
    };
    for (const auto &card : r.obstacles) {
        offer(card.bottom() + pitch);
        offer(card.top() - pitch);
    }
    for (const auto &line : r.occupied) {
        if (line.dy() != 0) continue;
        offer(line.y1() + pitch);
        offer(line.y1() - pitch);
    }
    std::sort(candidates.begin(), candidates.end(), [preferred](qreal a, qreal b) {
        const auto d = std::abs(a - preferred) - std::abs(b - preferred);
        return d == 0 ? a > b : d < 0;
    });
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    for (qreal y : candidates) {
        if (std::any_of(r.occupied.begin(), r.occupied.end(), [&](QLineF line) {
                return line.dy() == 0 && std::abs(line.y1() - y) < pitch
                       && std::min(x, z) < std::max(line.x1(), line.x2())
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

// Expand the search box until no inflated card straddles its boundary.
// A path outside this box can be projected onto its unobstructed perimeter.
// Include touching cards even when the initial box is just a line or point.
Cards detourCards(QPointF start, QPointF end, Cards cards)
{
    qreal left = std::min(start.x(), end.x()), right = std::max(start.x(), end.x());
    qreal top = std::min(start.y(), end.y()), bottom = std::max(start.y(), end.y());
    qsizetype used = 0;
    while (used < cards.size()) {
        const auto previous = used;
        for (auto i = used; i < cards.size(); ++i) {
            const auto card = cards.at(i);
            if (card.left() > right || card.right() < left
                || card.top() > bottom || card.bottom() < top) continue;
            left = std::min(left, card.left());
            right = std::max(right, card.right());
            top = std::min(top, card.top());
            bottom = std::max(bottom, card.bottom());
            cards.swapItemsAt(i, used++);
        }
        if (used == previous) break;
    }
    cards.resize(used);
    return cards;
}

// Sparse A* on the rectilinear grid formed by the inflated card sides.
// Only visited intersections need storage. The incoming axis is part of
// each state so the bend penalty also favours simpler paths at equal length.
Path detour(QPointF start, QPointF end, const Cards &allCards)
{
    const auto cards = detourCards(start, end, allCards);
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
            result = simplified(result);
            for (int i = 1; i < result.size(); ++i)
                if (!clear(result[i - 1], result[i], allCards)) return {};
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

// Move a pair of bends together after routing. This covers straight-through
// lanes and A* detours without adding wire coordinates to the search grid.
void separateLanes(Path &path, QPointF start, QPointF end, const Cards &cards,
                   const QVector<QLineF> &occupied)
{
    if (occupied.isEmpty()) return;
    QVector<qreal> lanes;
    for (int i = 1; i + 2 < path.size(); ++i) {
        auto &a = path[i];
        auto &b = path[i + 1];
        const bool vertical = a.x() == b.x();
        const auto across = [vertical](QPointF p) { return vertical ? p.x() : p.y(); };
        const auto along = [vertical](QPointF p) { return vertical ? p.y() : p.x(); };
        const qreal low = std::min(along(a), along(b)), high = std::max(along(a), along(b));
        lanes.clear();
        for (const auto &line : occupied) {
            const auto p = line.p1(), q = line.p2();
            if (across(p) == across(q) && low < std::max(along(p), along(q))
                && high > std::min(along(p), along(q)))
                lanes << across(p);
        }
        const qreal current = across(a);
        if (std::none_of(lanes.cbegin(), lanes.cend(), [current](qreal lane) {
                return std::abs(current - lane) < LanePitch;
            })) continue;

        const auto tryLane = [&](qreal next, qreal pitch) {
            // Try tighter spacing before extending the vertical legs of a
            // horizontal detour by more than one lane. Allow longer moves last.
            if (!vertical && pitch > MinLanePitch && std::abs(next - current) > LanePitch)
                return false;
            // Preserve the direction of both adjacent segments.
            const auto prev = path[i - 1], after = path[i + 2];
            if ((across(prev) - current) * (across(prev) - next) <= 0
                || (across(after) - current) * (across(after) - next) <= 0) return false;
            const QPointF p = vertical ? QPointF(next, a.y()) : QPointF(a.x(), next);
            const QPointF q = vertical ? QPointF(next, b.y()) : QPointF(b.x(), next);
            if (!clear(i == 1 ? start : prev, p, cards) || !clear(p, q, cards)
                || !clear(q, i + 3 == path.size() ? end : after, cards)) return false;
            a = p;
            b = q;
            return true;
        };
        // Try both sides at full pitch first. In a narrow passage keep the
        // strokes distinct without reducing the clearance around the cards.
        std::sort(lanes.begin(), lanes.end());
        for (qreal pitch : {LanePitch, qreal(8), MinLanePitch}) {
            qreal before = current, behind = current;
            for (qreal lane : lanes)
                if (std::abs(behind - lane) < pitch) behind = lane + pitch;
            for (auto it = lanes.crbegin(); it != lanes.crend(); ++it)
                if (std::abs(before - *it) < pitch) before = *it - pitch;
            if (behind - current < current - before) std::swap(before, behind);
            if (tryLane(before, pitch) || tryLane(behind, pitch)) break;
        }
    }
}

Path tryRoute(const Request &r, qreal margin, bool forwardOnly = false)
{
    const auto a = r.output.anchor;
    const auto b = r.input.anchor;
    const auto source = r.output.card.adjusted(-margin, -margin, margin, margin);
    const auto target = r.input.card.adjusted(-margin, -margin, margin, margin);
    const QPointF start(source.right(), a.y());
    const QPointF end = r.input.card.isNull() ? b : QPointF(target.left(), b.y());
    Cards cards;
    cards.reserve(r.obstacles.size() + 2);
    for (const auto &card : r.obstacles)
        cards << card.adjusted(-margin, -margin, margin, margin);
    if (!clear(a, start, cards) || !clear(end, b, cards)) return {};
    if (!clear(end, b, {source})) return {};
    cards << source;
    if (!r.input.card.isNull() && r.input.card != r.output.card) {
        if (!clear(a, start, {target})) return {};
        cards << target;
    }

    Path path;
    if (start.x() <= end.x()) {
        const qreal mid = (start.x() + end.x()) / 2;
        // Nest bends in port order, reversing the order for upward wires.
        const qreal rank = r.output.index - (r.output.count - 1) / 2.0;
        const qreal offset = (a.y() < b.y() ? -rank : rank) * LanePitch;
        for (qreal x : {std::clamp(mid + offset, start.x(), end.x()), mid}) {
            const QPointF p(x, a.y()), q(x, b.y());
            if (clear(start, p, cards) && clear(p, q, cards) && clear(q, end, cards)) {
                path = {p, q};
                break;
            }
            if (x == mid) break;
        }
    }
    if (path.isEmpty() && forwardOnly) return {};
    if (path.isEmpty() && !r.input.card.isNull())
        path = betweenRows(r, start, end, cards);
    if (path.isEmpty()) path = detour(start, end, cards);
    if (path.isEmpty()) return {};
    path.prepend(a);
    path.append(b);
    path = simplified(path);
    separateLanes(path, start, end, cards, r.occupied);
    return path;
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

CardIndex::CardIndex(QVector<QRectF> cards)
    : m_cards(std::move(cards))
{
    m_byTop.reserve(m_cards.size());
    for (int i = 0; i < m_cards.size(); ++i) {
        m_byTop.append(i);
        m_maxHeight = std::max(m_maxHeight, m_cards.at(i).height());
    }
    std::sort(m_byTop.begin(), m_byTop.end(), [this](int a, int b) {
        return m_cards.at(a).top() < m_cards.at(b).top();
    });
}

template<typename Match>
bool CardIndex::anyIn(const QRectF &area, Match match) const
{
    // Keep a small extra row margin for fractional positions. The final test
    // is still the same QRectF intersection as for a full scan.
    auto it = std::lower_bound(m_byTop.cbegin(), m_byTop.cend(), area.top() - m_maxHeight - 1,
        [this](int index, qreal y) { return m_cards.at(index).top() < y; });
    for (; it != m_byTop.cend(); ++it) {
        const auto &card = m_cards.at(*it);
        if (card.top() > area.bottom()) break;
        if (card.intersects(area) && match(*it)) return true;
    }
    return false;
}

bool CardIndex::intersects(const QRectF &area) const
{
    return anyIn(area, [](int) { return true; });
}

Path CardIndex::route(Request r, int source, int target) const
{
    const auto append = [&](int i) {
        if (i != source && i != target) r.obstacles.append(m_cards.at(i));
        return false;
    };
    const auto a = r.output.anchor, b = r.input.anchor;
    if (r.output.card.right() + r.clearance <= r.input.card.left() - r.clearance
        && a.x() <= r.output.card.right() && b.x() >= r.input.card.left() && !r.input.card.isNull()) {
        // The first forward attempt bends between the ports. Lane separation
        // preserves both horizontal directions, so it cannot leave this box.
        // Include clearance plus a rounding guard, and retain every prior lane.
        const auto extra = r.obstacles.size();
        const qreal pad = r.clearance + 1;
        anyIn(QRectF(a, b).normalized().adjusted(-pad, -pad, pad, pad), append);
        auto path = tryRoute(r, r.clearance, true);
        if (!path.isEmpty()) return path;
        r.obstacles.resize(extra);
    }
    // A detour or tighter pass can depend on distant cards. Always restore
    // the complete obstacle list in the original order for those attempts.
    r.obstacles.reserve(r.obstacles.size() + m_cards.size());
    for (int i = 0; i < m_cards.size(); ++i) append(i);
    return BlueprintV2Router::route(r);
}

} // namespace BlueprintV2Router
