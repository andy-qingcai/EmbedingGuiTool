#include "core/RingBuffer.h"
#include "core/SeriesBuffer.h"

#include <QtTest>

class TestCore : public QObject {
    Q_OBJECT
private slots:
    void ringWrapsAndReadsInOrder();
    void ringDropsOldestWhenFull();
    void seriesWrapsAndKeepsLatest();
    void summarizedHistoryKeepsOldRanges();
    void valueAtPrefersRawAndFallsBackToHistory();
    void transformScalesRawAndHistoryValues();
    void bucketsPreserveMinMax();
    void bucketsIgnoreOutsideRange();
};

void TestCore::ringWrapsAndReadsInOrder()
{
    RingBuffer ring(8);
    ring.append("abcdef", 6);
    QCOMPARE(ring.read(2), QByteArray("ab"));
    ring.append("ghij", 4); // wraps: cd ef gh ij
    QCOMPARE(ring.read(8), QByteArray("cdefghij"));
    QCOMPARE(ring.size(), 0);
}

void TestCore::ringDropsOldestWhenFull()
{
    RingBuffer ring(4);
    ring.append("abc", 3);
    ring.append("de", 2);
    QCOMPARE(ring.droppedBytes(), quint64(1));
    QCOMPARE(ring.readAll(), QByteArray("bcde"));
    ring.append("XYZWQ", 5);
    QCOMPARE(ring.readAll(), QByteArray("YZWQ"));
    QCOMPARE(ring.droppedBytes(), quint64(2));
}

void TestCore::seriesWrapsAndKeepsLatest()
{
    SeriesBuffer series(4);
    const PlotPoint points[] = {{1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}};
    series.append(points, 5);
    QCOMPARE(series.size(), qsizetype(4));
    QCOMPARE(series.summarizedPoints(), quint64(1));
    PlotPoint latest;
    QVERIFY(series.latest(&latest));
    QCOMPARE(latest.x, 5.0);
    // The evicted point is summarized, not lost: the visible range still
    // starts at x=1, so zooming out does not hide the oldest data.
    QCOMPARE(series.firstX(), 1.0);
}

void TestCore::summarizedHistoryKeepsOldRanges()
{
    SeriesBuffer series(4);
    const PlotPoint points[] = {{1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}};
    series.append(points, 5);
    const auto old = series.minMaxBuckets(1, 2, 2);
    QVERIFY(old[0].has);
    QCOMPARE(old[0].min, 1.0);
    QCOMPARE(old[0].max, 1.0);
    QVERIFY(old[1].has);
    QCOMPARE(old[1].min, 2.0);
    const auto recent = series.minMaxBuckets(4, 5, 2);
    QVERIFY(recent[0].has);
    QCOMPARE(recent[0].min, 4.0);
    QVERIFY(recent[1].has);
    QCOMPARE(recent[1].min, 5.0);
}

void TestCore::bucketsPreserveMinMax()
{
    SeriesBuffer series(100);
    const PlotPoint points[] = {{0, 10}, {0.4, -5}, {0.6, 20}, {1.0, 1}};
    series.append(points, 4);
    const auto buckets = series.minMaxBuckets(0, 1, 3);
    QCOMPARE(buckets.size(), size_t(3));
    QVERIFY(buckets[0].has);
    QCOMPARE(buckets[0].min, 10.0);
    QCOMPARE(buckets[0].max, 10.0);
    QVERIFY(buckets[1].has);
    QCOMPARE(buckets[1].min, -5.0);
    QCOMPARE(buckets[1].max, 20.0);
    QVERIFY(buckets[2].has);
    QCOMPARE(buckets[2].min, 1.0);
    QCOMPARE(buckets[2].max, 1.0);
}

void TestCore::bucketsIgnoreOutsideRange()
{
    SeriesBuffer series(10);
    const PlotPoint points[] = {{-1, 5}, {20, 7}, {30, 9}};
    series.append(points, 3);
    const auto buckets = series.minMaxBuckets(0, 10, 4);
    QVERIFY(std::none_of(buckets.begin(), buckets.end(),
                         [](const PlotBucket &bucket) { return bucket.has; }));
}

void TestCore::valueAtPrefersRawAndFallsBackToHistory()
{
    SeriesBuffer series(4);
    const PlotPoint points[] = {{1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}};
    series.append(points, 5);
    const SeriesValueAtX old = series.valueAt(1.0);
    QVERIFY(old.has);
    QVERIFY(old.summarized);
    QCOMPARE(old.min, 1.0);
    QCOMPARE(old.max, 1.0);
    const SeriesValueAtX recent = series.valueAt(4.2);
    QVERIFY(recent.has);
    QVERIFY(!recent.summarized);
    QCOMPARE(recent.y, 4.0);
    QVERIFY(!series.valueAt(9.0).has);
}

void TestCore::transformScalesRawAndHistoryValues()
{
    SeriesBuffer series(10);
    const PlotPoint points[] = {{1, 2}, {2, 3}};
    series.append(points, 2);
    series.setTransform(3.0, 1.0);
    QCOMPARE(series.valueAt(1.0).y, 7.0);
    const auto buckets = series.minMaxBuckets(0, 3, 3);
    bool found = false;
    for (const PlotBucket &bucket : buckets) {
        if (bucket.has) {
            QCOMPARE(bucket.min, 7.0);
            QCOMPARE(bucket.max, 10.0);
            found = true;
            break;
        }
    }
    QVERIFY(found);
    series.setTransform(-1.0, 0.0);
    QCOMPARE(series.valueAt(1.0).y, -2.0);
}

QTEST_APPLESS_MAIN(TestCore)
#include "tst_core.moc"
