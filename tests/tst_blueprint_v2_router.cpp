#include "app/blueprint_v2_router.h"

#include <QtTest/QtTest>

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
    QVERIFY(path.last().x() > path[path.size() - 2].x());
    QCOMPARE(path.first().y(), path[1].y());
    QCOMPARE(path.last().y(), path[path.size() - 2].y());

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
