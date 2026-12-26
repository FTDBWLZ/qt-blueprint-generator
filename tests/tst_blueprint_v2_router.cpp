#include "app/blueprint_v2_router.h"

#include <QtTest/QtTest>

#include <algorithm>

using namespace BlueprintV2Router;

namespace {

Request makeRequest(QRectF a, QRectF b)
{
    Request r;
    r.output = {{a.right(), a.center().y()}, a};
    r.input = {{b.left(), b.center().y()}, b};
    return r;
}

void checkRoute(const Request &r)
{
    const auto path = route(r);
    QVERIFY(path.size() >= 2);
    QCOMPARE(path, route(r));
    QCOMPARE(path.first(), r.output.anchor);
    QCOMPARE(path.last(), r.input.anchor);
    QVERIFY(path[1].x() > path.first().x());
    QCOMPARE(path.first().y(), path[1].y());
    if (!r.input.card.isNull()) {
        QVERIFY(path.last().x() > path[path.size() - 2].x());
        QCOMPARE(path.last().y(), path[path.size() - 2].y());
    }

    auto cards = r.obstacles;
    cards << r.output.card << r.input.card;
    for (int i = 1; i < path.size(); ++i) {
        const QLineF segment(path[i - 1], path[i]);
        QVERIFY((segment.dx() == 0) != (segment.dy() == 0));
        const auto bounds = QRectF(segment.p1(), segment.p2()).normalized();
        for (const auto &card : cards) {
            if (card.isNull()) continue;
            QVERIFY(bounds.left() >= card.right() || bounds.right() <= card.left()
                    || bounds.bottom() <= card.top() || bounds.top() >= card.bottom());
        }
    }
}

} // namespace

class TestBlueprintV2Router : public QObject
{
    Q_OBJECT

private slots:
    void layouts_data()
    {
        QTest::addColumn<QPointF>("offset");
        QTest::addColumn<QVector<QRectF>>("obstacles");
        const QVector<QRectF> none;
        QTest::newRow("start-above") << QPointF(1, 300) << none;
        QTest::newRow("start-below") << QPointF(-1, -300) << none;
        QTest::newRow("half-overlap") << QPointF(100, 300) << none;
        QTest::newRow("third-card") << QPointF(1, 360) << QVector<QRectF>{{-40, 150, 280, 100}};
        QTest::newRow("forward") << QPointF(340, 0) << none;
        QTest::newRow("backward") << QPointF(-340, 0) << none;
        QTest::newRow("narrow") << QPointF(204, 90) << none;
        QTest::newRow("maze") << QPointF(800, 140)
                             << QVector<QRectF>{{290, -100, 180, 240}, {560, 30, 150, 300}};
    }

    void layouts()
    {
        QFETCH(QPointF, offset);
        QFETCH(QVector<QRectF>, obstacles);
        const QRectF card(0, 0, 200, 100);
        auto r = makeRequest(card, card.translated(offset));
        r.obstacles = obstacles;
        checkRoute(r);
    }

    void indexedRoutingMatchesFullRouting()
    {
        // Same coordinates as another card do not confer endpoint privileges.
        QVector<QRectF> cards{{10.25, -20.75, 200, 100}, {460.25, 270, 200, 100},
                              {210.25, 300, 190, 80}, {300, 100, 70, 15},
                              {620, 100, 90, 70}, {460.25, 270, 200, 100}};
        for (int i = 0; i < 75; ++i)
            cards.append({double(i % 15 * 330), double(i / 15 * 220 + 450), 200, 100});
        const CardIndex index(cards);
        const auto compare = [&](int from, int to, int rank) {
            auto request = makeRequest(cards.at(from), cards.at(to));
            request.output.index = rank;
            request.output.count = 3;
            const auto a = request.output.anchor, b = request.input.anchor;
            const qreal mid = (a.x() + b.x()) / 2;
            request.occupied << QLineF(mid, a.y(), mid, b.y()) << QLineF(a.x(), 240, b.x(), 240);
            const auto accelerated = index.route(request, from, to);
            for (int i = 0; i < cards.size(); ++i)
                if (i != from && i != to) request.obstacles.append(cards.at(i));
            QCOMPARE(accelerated, route(request));
        };
        for (int i = 0; i < cards.size() - 1; ++i) {
            compare(i, i + 1, i % 3);
            compare(i + 1, i, 0);
            if (i + 16 < cards.size()) compare(i, i + 16, 1);
        }
        for (int i = 0; i < 600; ++i) {
            const QRectF area(i * 7.25, i * 11 % 1500 - 40.75, i % 2 ? 1.0 : 120.0, 40);
            QCOMPARE(index.intersects(area), std::any_of(cards.cbegin(), cards.cend(),
                [&](const QRectF &card) { return card.intersects(area); }));
        }
    }

    void obstructionMoves()
    {
        auto r = makeRequest({0, 0, 200, 100}, {600, 0, 200, 100});
        const auto direct = route(r);
        QCOMPARE(direct.size(), 2);
        r.obstacles << QRectF(300, 0, 200, 100);
        checkRoute(r);
        QVERIFY(route(r) != direct);
        r.obstacles[0].translate(0, 200);
        QCOMPARE(route(r), direct);
        r.obstacles[0].moveTo(150, 0);
        QVERIFY(route(r).isEmpty());
    }

    void detourExpandsThroughTouchingCards()
    {
        auto r = makeRequest({1008, 0, 336, 198}, {0, 0, 336, 198});
        r.obstacles = {{-336, -198, 336, 198}, {-336, 198, 336, 198}};
        checkRoute(r);
        const auto open = route(r);
        for (int i = 0; i < 100; ++i)
            r.obstacles << QRectF(1600 + i * 480, 1200 + i * 240, 336, 198);
        QCOMPARE(route(r), open);

        // The left wall is outside the original bounds. Only the top and
        // bottom walls bring it into range, after it has already been visited.
        r.obstacles.prepend(QRectF(-672, 0, 336, 198));
        QVERIFY(route(r).isEmpty());
        r.obstacles.removeFirst();
        QCOMPARE(route(r), open);
    }

    void freePreviewDetoursWithAlignedEndpoints()
    {
        Request r;
        r.output = {{200, 50}, {0, 0, 200, 100}};
        r.input.anchor = {500, 50}; // Initial search area is a horizontal line.
        r.obstacles << QRectF(300, 0, 100, 100);
        checkRoute(r);

        r.input.anchor = {200 + r.clearance, 300}; // Vertical line on the source boundary.
        r.obstacles[0] = QRectF(180, 130, 80, 70);
        checkRoute(r);
    }

    void fractionalTranslationPreservesNarrowGap()
    {
        for (qreal dx : {0.0, 0.1}) {
            const auto r = makeRequest({688 + dx, 0, 336, 158}, {1026 + dx, 0, 336, 158});
            checkRoute(r);
            QCOMPARE(route(r).size(), 2);
        }
    }

    void parallelForwardLanes()
    {
        auto r = makeRequest({0, 0, 336, 198}, {720, 240, 336, 198});
        r.input.count = r.output.count = 2;
        r.output.anchor.setY(118);
        r.input.anchor.setY(358);
        checkRoute(r);
        const auto first = route(r);
        r.input.index = r.output.index = 1;
        r.output.anchor.setY(158);
        r.input.anchor.setY(398);
        checkRoute(r);
        const auto second = route(r);
        QCOMPARE(first.size(), 4);
        QCOMPARE(second.size(), 4);
        QVERIFY(first[1].x() - second[1].x() >= 12);
    }

    void narrowForwardLanesKeepCardClearance()
    {
        const auto check = [](QRectF a, QRectF b, QRectF c, QRectF d, int outputs, qreal minPitch) {
            auto first = makeRequest(a, c);
            first.output.count = outputs;
            first.output.anchor.setY(a.top() + 118);
            first.input.anchor.setY(c.top() + 118);
            first.obstacles = {b, d};
            checkRoute(first);
            const auto ac = route(first);
            QCOMPARE(ac.size(), 4);

            auto second = makeRequest(b, d);
            second.output.anchor.setY(b.top() + 118);
            second.input.anchor.setY(d.top() + 118);
            second.obstacles = {a, c};
            second.occupied << QLineF(ac[1], ac[2]);
            checkRoute(second);
            const auto bd = route(second);
            QCOMPARE(bd.size(), 4);
            QVERIFY(qAbs(ac[1].x() - bd[1].x()) >= minPitch);
            QVERIFY(bd[1].x() >= b.right() + second.clearance);
            QVERIFY(bd[1].x() <= d.left() - second.clearance);
        };
        const QRectF a(0, 0, 336, 158), b(0, 240, 336, 158);
        check(a, b, {408, 480, 336, 158}, {408, 720, 336, 158}, 1, 12);
        check(a, b, {384, 480, 336, 158}, {384, 720, 336, 158}, 1, 8);
        check(a, b, {380, 480, 336, 158}, {380, 720, 336, 158}, 1, 6);
        // The first of three outputs can occupy the next wire's midpoint, too.
        check({0, 360, 336, 238}, {24, 0, 336, 158}, {408, 720, 336, 158}, {408, 1080, 336, 158}, 3, 8);
    }

    void occupiedVerticalLaneOnDetour()
    {
        auto r = makeRequest({0, 0, 200, 100}, {600, 0, 200, 100});
        r.obstacles << QRectF(300, 0, 200, 100);
        const auto path = route(r);
        QVERIFY(path.size() >= 6);
        r.occupied << QLineF(path[1], path[2]);
        checkRoute(r);
        const auto shifted = route(r);
        QVERIFY(shifted.size() >= 6);
        QVERIFY(qAbs(shifted[1].x() - path[1].x()) >= 12);
    }

    void occupiedHorizontalLaneOnDetour()
    {
        auto r = makeRequest({0, 0, 200, 100}, {600, 0, 200, 100});
        r.obstacles << QRectF(300, 0, 200, 100);
        const auto path = route(r);
        QCOMPARE(path.size(), 6);
        // Only the long run past the card is taken; the bends beside it are free.
        r.occupied << QLineF(path[2], path[3]);
        checkRoute(r);
        const auto shifted = route(r);
        QCOMPARE(shifted.size(), 6);
        QVERIFY(qAbs(shifted[2].y() - path[2].y()) >= 12);
    }

    void crowdedHorizontalDetourUsesNearbyGap()
    {
        auto r = makeRequest({0, 0, 200, 100}, {600, 0, 200, 100});
        r.obstacles << QRectF(300, 0, 200, 100);
        const auto first = route(r);
        QCOMPARE(first.size(), 6);
        r.occupied << QLineF(first[2], first[3]);
        const auto second = route(r);
        QCOMPARE(second.size(), 6);
        r.occupied << QLineF(second[2], second[3]);

        // The gap between the two occupied lanes can fit a third stroke.
        checkRoute(r);
        const auto third = route(r);
        QCOMPARE(third.size(), 6);
        const qreal y = third[2].y();
        QVERIFY(qAbs(y - first[2].y()) >= 6);
        QVERIFY(qAbs(y - second[2].y()) >= 6);
        QVERIFY(qAbs(y - first[2].y()) <= 12);
    }

    void parallelLanes()
    {
        auto r = makeRequest({0, 0, 200, 100}, {0, 240, 200, 100});
        r.input.count = r.output.count = 3;
        QSet<qreal> lanes;
        for (int i = 0; i < 3; ++i) {
            r.input.index = r.output.index = i;
            checkRoute(r);
            const auto points = route(r);
            QCOMPARE(points.size(), 6);
            lanes.insert(points[2].y());
        }
        QCOMPARE(lanes.size(), 3);
    }
};

QTEST_APPLESS_MAIN(TestBlueprintV2Router)
#include "tst_blueprint_v2_router.moc"
