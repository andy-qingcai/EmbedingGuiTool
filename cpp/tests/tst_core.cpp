#include "core/RingBuffer.h"
#include "core/SeriesBuffer.h"

#include <QtTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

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
    void narrowViewReachesOnlyVisibleRawPoints();
    void bucketBoundariesMatchTheVisibleSlice();
    void revisionTracksStoredDataChanges();
    void wrappedHistoryAnswersNarrowQueries();
    void gapsMarkTheBucketsTheyFallInto();
    void gapCountIsBoundedAndCleared();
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

void TestCore::narrowViewReachesOnlyVisibleRawPoints()
{
    constexpr int kCount = 100000;
    SeriesBuffer series(kCount);
    std::vector<PlotPoint> points(static_cast<size_t>(kCount));
    for (int i = 0; i < kCount; ++i) {
        const double x = static_cast<double>(i) / 100.0; // 0 .. 999.99
        double y = std::sin(x);
        if (i == 10 || i == 90000) {
            y += 500.0; // spikes far outside the queried window
        }
        points[static_cast<size_t>(i)] = {x, y};
    }
    series.append(points.data(), kCount);

    // The window is 0.1% of the stored x range; the spikes at x=0.1 and
    // x=900 must not contribute to any bucket.
    const auto buckets = series.minMaxBuckets(500.0, 501.0, 1200);
    QCOMPARE(buckets.size(), size_t(1200));
    int nonEmpty = 0;
    for (const PlotBucket &bucket : buckets) {
        if (!bucket.has) {
            continue;
        }
        ++nonEmpty;
        QVERIFY(bucket.min >= -1.0 - 1e-9);
        QVERIFY(bucket.max <= 1.0 + 1e-9);
    }
    // Samples are 0.01 apart, so 101 points (x=500.00 .. 501.00) fall in the
    // window and land in distinct buckets out of 1200.
    QVERIFY(nonEmpty >= 95);
    QVERIFY(nonEmpty <= 101);
}

void TestCore::bucketBoundariesMatchTheVisibleSlice()
{
    // Empty buffer: the requested shape is returned, nothing is marked.
    SeriesBuffer empty(16);
    const auto emptyBuckets = empty.minMaxBuckets(0.0, 10.0, 4);
    QCOMPARE(emptyBuckets.size(), size_t(4));
    QVERIFY(std::none_of(emptyBuckets.begin(), emptyBuckets.end(),
                         [](const PlotBucket &bucket) { return bucket.has; }));

    SeriesBuffer series(100);
    const PlotPoint points[] = {{1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}};
    series.append(points, 5);

    // Exact first and last samples are included, one per bucket.
    const auto exact = series.minMaxBuckets(1.0, 5.0, 5);
    QCOMPARE(exact.size(), size_t(5));
    for (int i = 0; i < 5; ++i) {
        const PlotBucket &bucket = exact[static_cast<size_t>(i)];
        QVERIFY(bucket.has);
        QCOMPARE(bucket.min, static_cast<double>(i + 1));
        QCOMPARE(bucket.max, static_cast<double>(i + 1));
    }

    // A window bounded between samples keeps the samples inside it and drops
    // the neighbours just outside (x=1 and x=5).
    const auto inside = series.minMaxBuckets(1.5, 4.5, 4);
    QVERIFY(!inside[0].has);
    QCOMPARE(inside[1].min, 2.0);
    QCOMPARE(inside[2].min, 3.0);
    QCOMPARE(inside[3].min, 4.0);

    // Ranges entirely before / after the samples and the gap between two
    // adjacent samples stay empty.
    const auto before = series.minMaxBuckets(-10.0, 0.5, 8);
    QVERIFY(std::none_of(before.begin(), before.end(),
                         [](const PlotBucket &bucket) { return bucket.has; }));
    const auto after = series.minMaxBuckets(5.5, 6.0, 8);
    QVERIFY(std::none_of(after.begin(), after.end(),
                         [](const PlotBucket &bucket) { return bucket.has; }));
    const auto gap = series.minMaxBuckets(4.2, 4.8, 8);
    QVERIFY(std::none_of(gap.begin(), gap.end(),
                         [](const PlotBucket &bucket) { return bucket.has; }));

    // Degenerate range (xMin == xMax) has no visible slice.
    const auto degenerate = series.minMaxBuckets(1.0, 1.0, 1);
    QCOMPARE(degenerate.size(), size_t(1));
    QVERIFY(!degenerate[0].has);

    // Single-sample windows at both ends include exactly that sample.
    const auto firstEdge = series.minMaxBuckets(1.0, 1.01, 1);
    QCOMPARE(firstEdge[0].min, 1.0);
    const auto lastEdge = series.minMaxBuckets(4.99, 5.0, 1);
    QCOMPARE(lastEdge[0].min, 5.0);

    // Duplicate x values on a window edge are all included.
    SeriesBuffer duplicate(10);
    const PlotPoint repeated[] = {{1, 1}, {1, 5}, {2, 2}};
    duplicate.append(repeated, 3);
    const auto edge = duplicate.minMaxBuckets(1.0, 1.5, 2);
    QVERIFY(edge[0].has);
    QCOMPARE(edge[0].min, 1.0);
    QCOMPARE(edge[0].max, 5.0);
    QVERIFY(!edge[1].has);
}

void TestCore::revisionTracksStoredDataChanges()
{
    SeriesBuffer series(8);
    const quint64 created = series.revision();
    series.append(nullptr, 0);
    QCOMPARE(series.revision(), created); // nothing stored, nothing changed
    series.append(1.0, 1.0);
    const quint64 appended = series.revision();
    QVERIFY(appended > created);

    series.setTransform(2.0, 1.0);
    const quint64 transformed = series.revision();
    QVERIFY(transformed > appended);
    QCOMPARE(series.valueAt(1.0).y, 3.0);

    // A rejected transform leaves display data untouched.
    series.setTransform(std::numeric_limits<double>::infinity(), 0.0);
    QCOMPARE(series.revision(), transformed);
    QCOMPARE(series.gain(), 2.0);

    series.clear();
    const quint64 cleared = series.revision();
    QVERIFY(cleared > transformed);
    QCOMPARE(series.size(), qsizetype(0));
    QCOMPARE(series.summarizedPoints(), quint64(0));

    series.append(2.0, 2.0);
    QVERIFY(series.revision() > cleared);
}

void TestCore::wrappedHistoryAnswersNarrowQueries()
{
    constexpr qsizetype kCapacity = 512;
    constexpr int kCount = 1536;
    SeriesBuffer series(kCapacity);
    std::vector<PlotPoint> points(static_cast<size_t>(kCount));
    for (int i = 0; i < kCount; ++i) {
        // Blocks 0..2 (x=0..767) are constant 0, block 3 (x=768..1023) holds
        // -1..3, and the raw ring (x=1024..1535) holds -2..2.
        double y = 0.0;
        if (i >= 1024) {
            y = (i % 2 == 0) ? 2.0 : -2.0;
        } else if (i >= 768) {
            y = (i % 2 == 0) ? 3.0 : -1.0;
        }
        points[static_cast<size_t>(i)] = {static_cast<double>(i), y};
    }
    series.append(points.data(), kCount);
    QCOMPARE(series.size(), kCapacity);
    QCOMPARE(series.summarizedPoints(), quint64(1024));
    QCOMPARE(series.firstX(), 0.0);
    QCOMPARE(series.lastX(), 1535.0);

    auto onlyValue = [](const std::vector<PlotBucket> &buckets, double expectedMin,
                        double expectedMax) {
        bool any = false;
        for (const PlotBucket &bucket : buckets) {
            if (!bucket.has) {
                continue;
            }
            any = true;
            if (bucket.min != expectedMin || bucket.max != expectedMax) {
                return false;
            }
        }
        return any;
    };
    auto envelope = [](const std::vector<PlotBucket> &buckets) {
        PlotBucket total;
        for (const PlotBucket &bucket : buckets) {
            if (!bucket.has) {
                continue;
            }
            if (!total.has) {
                total = bucket;
            } else {
                total.min = std::min(total.min, bucket.min);
                total.max = std::max(total.max, bucket.max);
            }
        }
        return total;
    };

    // Summarized-only windows: the search starts at the right block...
    QVERIFY(onlyValue(series.minMaxBuckets(100, 200, 100), 0.0, 0.0));
    QVERIFY(onlyValue(series.minMaxBuckets(800, 900, 100), -1.0, 3.0));
    // ...and stops before blocks that start right of the window (block 3
    // would add its -1..3 envelope if the scan ran to the end).
    QVERIFY(onlyValue(series.minMaxBuckets(500, 600, 100), 0.0, 0.0));
    // Raw-only windows still see the wrapped ring in logical x order.
    QVERIFY(onlyValue(series.minMaxBuckets(1024, 1024.5, 10), 2.0, 2.0));
    QVERIFY(onlyValue(series.minMaxBuckets(1535, 1535.5, 10), -2.0, -2.0));
    const PlotBucket rawEnvelope = envelope(series.minMaxBuckets(1200, 1300, 100));
    QVERIFY(rawEnvelope.has);
    QCOMPARE(rawEnvelope.min, -2.0);
    QCOMPARE(rawEnvelope.max, 2.0);
    // Windows before the retained history stay empty.
    const auto before = series.minMaxBuckets(-100, -50, 10);
    QVERIFY(std::none_of(before.begin(), before.end(),
                         [](const PlotBucket &bucket) { return bucket.has; }));

    // A window across the history/raw seam sees both envelopes.
    const auto seam = series.minMaxBuckets(1000, 1100, 200);
    bool sawHistory = false;
    bool sawRaw = false;
    for (const PlotBucket &bucket : seam) {
        if (!bucket.has) {
            continue;
        }
        sawHistory = sawHistory || bucket.max == 3.0;
        sawRaw = sawRaw || bucket.min == -2.0;
    }
    QVERIFY(sawHistory);
    QVERIFY(sawRaw);

    // A negative gain swaps the envelope ends for both history and raw data.
    series.setTransform(-2.0, 1.0);
    QVERIFY(onlyValue(series.minMaxBuckets(800, 900, 100), -5.0, 3.0));
    const PlotBucket transformedEnvelope = envelope(series.minMaxBuckets(1200, 1300, 100));
    QVERIFY(transformedEnvelope.has);
    QCOMPARE(transformedEnvelope.min, -3.0);
    QCOMPARE(transformedEnvelope.max, 5.0);
    QCOMPARE(series.valueAt(1300.0).y, -3.0);
}

void TestCore::gapsMarkTheBucketsTheyFallInto()
{
    SeriesBuffer series(1024);
    for (int i = 0; i < 10; ++i) {
        series.append(static_cast<double>(i), 0.0);
    }
    QCOMPARE(series.gapCount(), qsizetype(0));
    series.appendGap(); // after x = 9
    QCOMPARE(series.gapCount(), qsizetype(1));
    // No gap in the middle of the data yet: the last column is marked.
    const auto tail = series.minMaxBuckets(0, 10, 10);
    QVERIFY(tail.back().gapBefore);

    series.appendGap(4.5);
    QCOMPARE(series.gapCount(), qsizetype(2));
    const auto buckets = series.minMaxBuckets(0, 10, 10);
    QCOMPARE(buckets.size(), size_t(10));
    // x=4 lands in column 4, x=5 in column 5; the gap must break before 5.
    QVERIFY(!buckets[4].gapBefore);
    QVERIFY(buckets[5].gapBefore);

    // Duplicate markers are ignored and a marker outside the view is invisible.
    series.appendGap(4.5);
    QCOMPARE(series.gapCount(), qsizetype(2));
    const auto left = series.minMaxBuckets(0, 2, 10);
    QVERIFY(std::none_of(left.begin(), left.end(),
                         [](const PlotBucket &bucket) { return bucket.gapBefore; }));

    // Clearing data also clears the gaps.
    series.clear();
    QCOMPARE(series.gapCount(), qsizetype(0));
}

void TestCore::gapCountIsBoundedAndCleared()
{
    SeriesBuffer series(16);
    series.append(0.0, 0.0);
    for (int i = 0; i < 5000; ++i) {
        series.appendGap(static_cast<double>(i) + 0.5);
    }
    // 4096 is the documented cap; the oldest markers are dropped first.
    QCOMPARE(series.gapCount(), qsizetype(4096));
    const auto buckets = series.minMaxBuckets(4990, 5005, 30);
    QVERIFY(std::any_of(buckets.begin(), buckets.end(),
                        [](const PlotBucket &bucket) { return bucket.gapBefore; }));
}

QTEST_APPLESS_MAIN(TestCore)
#include "tst_core.moc"
