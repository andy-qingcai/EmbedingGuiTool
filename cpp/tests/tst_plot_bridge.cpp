#include "tools/plot/application/PlotBridge.h"

#include <QSignalSpy>
#include <QtTest>

#include <thread>

using egt::plot::PlotBridge;
using egt::plot::Sample;
using egt::plot::SeriesBatch;

namespace {

SeriesBatch makeBatch(int series, int count, bool gap = false, double base = 0.0)
{
    SeriesBatch batch;
    batch.series = series;
    batch.name = QStringLiteral("series-%1").arg(series);
    batch.sourceId = QStringLiteral("sim");
    batch.gap = gap;
    batch.samples.reserve(count);
    for (int i = 0; i < count; ++i) {
        batch.samples.append(Sample{base + i, base + i * 0.5});
    }
    return batch;
}

QList<SeriesBatch> takeBatches(QSignalSpy &spy, int *dropped = nullptr)
{
    if (spy.isEmpty()) {
        return {};
    }
    const QList<QVariant> arguments = spy.takeFirst();
    if (dropped != nullptr) {
        *dropped = arguments.size() > 1 ? arguments.at(1).toInt() : -1;
    }
    return arguments.isEmpty() ? QList<SeriesBatch>{}
                               : arguments.at(0).value<QList<SeriesBatch>>();
}

} // namespace

class TestPlotBridge : public QObject {
    Q_OBJECT
private slots:
    void deliversQueuedBatchesInOrder();
    void timerIsTheOnlyDrainClock();
    void stopFlushesPendingBatches();
    void startAndStopAreIdempotent();
    void dropsOldestBatchesWhenCountOverflows();
    void dropsOldestBatchesWhenByteBudgetOverflows();
    void oversizeBatchIsDroppedAndReported();
    void marksTheNextDeliveryAfterOverflow();
    void preservesAnExistingGapFlag();
    void emptySubmissionAndEmptyBatch();
    void acceptsSubmissionsFromAnotherThread();
    void slotsRunWithoutTheInternalLock();
};

void TestPlotBridge::deliversQueuedBatchesInOrder()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();
    QVERIFY(bridge.isRunning());

    bridge.submit({makeBatch(3, 2), makeBatch(1, 1)});
    bridge.submit({makeBatch(2, 3)});

    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 1000);
    int dropped = -1;
    const QList<SeriesBatch> batches = takeBatches(spy, &dropped);
    QCOMPARE(dropped, 0);
    QCOMPARE(batches.size(), 3);
    QCOMPARE(batches.at(0).series, 3);
    QCOMPARE(batches.at(1).series, 1);
    QCOMPARE(batches.at(2).series, 2);
    QCOMPARE(batches.at(0).samples.size(), 2);
    QCOMPARE(batches.at(1).samples.size(), 1);
    QCOMPARE(batches.at(2).samples.size(), 3);
    QCOMPARE(batches.at(0).samples.at(1).y, 0.5);
    QCOMPARE(bridge.queuedBatches(), 0);
    QCOMPARE(bridge.queuedBytes(), qint64(0));
    QCOMPARE(bridge.droppedBatches(), quint64(0));
    bridge.stop();
}

void TestPlotBridge::timerIsTheOnlyDrainClock()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);

    // A stopped bridge must not drain: the queue holds the batch until the
    // timer is started.
    bridge.submit({makeBatch(0, 1)});
    QTest::qWait(PlotBridge::kDrainIntervalMs * 3);
    QCOMPARE(spy.count(), 0);
    QCOMPARE(bridge.queuedBatches(), 1);

    bridge.start();
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 1000);
    QCOMPARE(bridge.queuedBatches(), 0);
    bridge.stop();
}

void TestPlotBridge::stopFlushesPendingBatches()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();
    bridge.submit({makeBatch(7, 2)});
    QCOMPARE(spy.count(), 0);

    bridge.stop();
    // stop() flushes synchronously, without waiting for the timer.
    QCOMPARE(spy.count(), 1);
    QVERIFY(!bridge.isRunning());
    int dropped = -1;
    const QList<SeriesBatch> batches = takeBatches(spy, &dropped);
    QCOMPARE(dropped, 0);
    QCOMPARE(batches.size(), 1);
    QCOMPARE(batches.first().series, 7);
    QCOMPARE(batches.first().samples.size(), 2);
    QCOMPARE(bridge.queuedBatches(), 0);
}

void TestPlotBridge::startAndStopAreIdempotent()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);

    bridge.start();
    bridge.start();
    QVERIFY(bridge.isRunning());

    bridge.submit({makeBatch(0, 1)});
    bridge.stop();
    QCOMPARE(spy.count(), 1);
    QCOMPARE(bridge.queuedBatches(), 0);
    const QList<SeriesBatch> first = takeBatches(spy);
    QCOMPARE(first.size(), 1);
    QCOMPARE(first.first().series, 0);

    // A second stop() is a no-op: no extra emission.
    bridge.stop();
    QCOMPARE(spy.count(), 0);
    QVERIFY(!bridge.isRunning());

    // Submissions while stopped stay queued (bounded) and are delivered after
    // the next start().
    bridge.submit({makeBatch(1, 1)});
    QTest::qWait(PlotBridge::kDrainIntervalMs * 3);
    QCOMPARE(spy.count(), 0);
    QCOMPARE(bridge.queuedBatches(), 1);

    bridge.start();
    bridge.start();
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 1000);
    const QList<SeriesBatch> second = takeBatches(spy);
    QCOMPARE(second.size(), 1);
    QCOMPARE(second.first().series, 1);
    bridge.stop();
}

void TestPlotBridge::dropsOldestBatchesWhenCountOverflows()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();

    constexpr int kExtra = 3;
    const int total = PlotBridge::kMaxQueuedBatches + kExtra;
    for (int i = 0; i < total; ++i) {
        bridge.submit({makeBatch(i, 1)});
    }
    QCOMPARE(bridge.queuedBatches(), PlotBridge::kMaxQueuedBatches);
    QCOMPARE(bridge.droppedBatches(), quint64(kExtra));

    bridge.stop();
    QCOMPARE(spy.count(), 1);
    int dropped = -1;
    const QList<SeriesBatch> batches = takeBatches(spy, &dropped);
    QCOMPARE(dropped, kExtra);
    QCOMPARE(batches.size(), PlotBridge::kMaxQueuedBatches);
    // The oldest kExtra batches were evicted; the newest survived in order.
    QCOMPARE(batches.first().series, kExtra);
    QCOMPARE(batches.last().series, total - 1);
    for (const SeriesBatch &batch : batches) {
        QVERIFY(batch.gap);
    }
    QCOMPARE(bridge.droppedSamples(), quint64(kExtra));
}

void TestPlotBridge::dropsOldestBatchesWhenByteBudgetOverflows()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);

    SeriesBatch heavy = makeBatch(0, 1000000);
    SeriesBatch light = makeBatch(1, 100000);
    QVERIFY(PlotBridge::estimatedBytes(heavy) <= PlotBridge::kMaxQueuedBytes);
    QVERIFY(PlotBridge::estimatedBytes(heavy) + PlotBridge::estimatedBytes(light)
            > PlotBridge::kMaxQueuedBytes);

    bridge.start();
    bridge.submit({heavy});
    QCOMPARE(bridge.queuedBatches(), 1);
    QCOMPARE(bridge.queuedBytes(), PlotBridge::estimatedBytes(heavy));

    bridge.submit({light});
    // The byte bound evicted the oldest batch (heavy); light remains.
    QCOMPARE(bridge.queuedBatches(), 1);
    QCOMPARE(bridge.queuedBytes(), PlotBridge::estimatedBytes(light));
    QCOMPARE(bridge.droppedBatches(), quint64(1));

    bridge.stop();
    QCOMPARE(spy.count(), 1);
    int dropped = -1;
    const QList<SeriesBatch> batches = takeBatches(spy, &dropped);
    QCOMPARE(dropped, 1);
    QCOMPARE(batches.size(), 1);
    QCOMPARE(batches.first().series, 1);
    QVERIFY(batches.first().gap);
}

void TestPlotBridge::oversizeBatchIsDroppedAndReported()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();

    const int tooMany = static_cast<int>(
        PlotBridge::kMaxQueuedBytes / PlotBridge::kBytesPerSample + 1);
    bridge.submit({makeBatch(0, tooMany)});
    QCOMPARE(bridge.queuedBatches(), 0);
    QCOMPARE(bridge.droppedBatches(), quint64(1));

    // Nothing was deliverable, but the drop is reported as a notice-only
    // emission.
    bridge.stop();
    QCOMPARE(spy.count(), 1);
    int dropped = -1;
    const QList<SeriesBatch> notice = takeBatches(spy, &dropped);
    QVERIFY(notice.isEmpty());
    QCOMPARE(dropped, 1);
    QCOMPARE(spy.count(), 0);

    // The pending gap survives a notice-only emission: the next data breaks
    // the line.
    bridge.start();
    bridge.submit({makeBatch(1, 1)});
    bridge.stop();
    QCOMPARE(spy.count(), 1);
    const QList<SeriesBatch> batches = takeBatches(spy, &dropped);
    QCOMPARE(dropped, 0);
    QCOMPARE(batches.size(), 1);
    QVERIFY(batches.first().gap);
}

void TestPlotBridge::marksTheNextDeliveryAfterOverflow()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();

    constexpr int kExtra = 5;
    const int total = PlotBridge::kMaxQueuedBatches + kExtra;
    for (int i = 0; i < total; ++i) {
        bridge.submit({makeBatch(i, 1)});
    }
    bridge.stop();

    QCOMPARE(spy.count(), 1);
    int dropped = -1;
    const QList<SeriesBatch> first = takeBatches(spy, &dropped);
    QCOMPARE(dropped, kExtra);
    QCOMPARE(first.size(), PlotBridge::kMaxQueuedBatches);
    for (const SeriesBatch &batch : first) {
        QVERIFY(batch.gap);
    }

    // The gap flag is consumed by that delivery: a later, uninterrupted batch
    // keeps its own (false) flag.
    bridge.start();
    bridge.submit({makeBatch(1000, 1)});
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 1000);
    const QList<SeriesBatch> second = takeBatches(spy, &dropped);
    QCOMPARE(dropped, 0);
    QCOMPARE(second.size(), 1);
    QCOMPARE(second.first().series, 1000);
    QVERIFY(!second.first().gap);
    bridge.stop();
}

void TestPlotBridge::preservesAnExistingGapFlag()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();

    bridge.submit({makeBatch(0, 1, true), makeBatch(1, 1, false)});
    bridge.stop();

    QCOMPARE(spy.count(), 1);
    int dropped = -1;
    const QList<SeriesBatch> batches = takeBatches(spy, &dropped);
    QCOMPARE(dropped, 0);
    QCOMPARE(batches.size(), 2);
    QVERIFY(batches.at(0).gap);
    QVERIFY(!batches.at(1).gap);
}

void TestPlotBridge::emptySubmissionAndEmptyBatch()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();

    bridge.submit({});
    QTest::qWait(PlotBridge::kDrainIntervalMs * 3);
    QCOMPARE(spy.count(), 0);
    QCOMPARE(bridge.queuedBatches(), 0);

    // A batch with zero samples is still a valid, ordered transport item.
    bridge.submit({makeBatch(4, 0)});
    QCOMPARE(bridge.queuedBatches(), 1);
    bridge.stop();
    QCOMPARE(spy.count(), 1);
    int dropped = -1;
    const QList<SeriesBatch> batches = takeBatches(spy, &dropped);
    QCOMPARE(dropped, 0);
    QCOMPARE(batches.size(), 1);
    QCOMPARE(batches.first().series, 4);
    QVERIFY(batches.first().samples.isEmpty());
    QVERIFY(!batches.first().gap);
}

void TestPlotBridge::acceptsSubmissionsFromAnotherThread()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bridge.start();

    std::thread producer([&bridge]() {
        for (int i = 0; i < 50; ++i) {
            bridge.submit({makeBatch(i, 1)});
        }
    });
    producer.join();

    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 1000);
    const QList<SeriesBatch> batches = takeBatches(spy);
    QCOMPARE(batches.size(), 50);
    for (int i = 0; i < batches.size(); ++i) {
        QCOMPARE(batches.at(i).series, i);
    }
    bridge.stop();
}

void TestPlotBridge::slotsRunWithoutTheInternalLock()
{
    PlotBridge bridge;
    QSignalSpy spy(&bridge, &PlotBridge::batchesReady);
    bool callbackRan = false;
    int queuedSeenInCallback = -1;
    qint64 bytesSeenInCallback = -1;
    QObject::connect(&bridge, &PlotBridge::batchesReady, &bridge,
                     [&](const QList<SeriesBatch> &, int) {
                         // These getters lock the same mutex the bridge uses.
                         // They would deadlock if deliver() emitted under it.
                         queuedSeenInCallback = bridge.queuedBatches();
                         bytesSeenInCallback = bridge.queuedBytes();
                         callbackRan = true;
                     });

    bridge.start();
    bridge.submit({makeBatch(0, 2)});
    QTRY_VERIFY_WITH_TIMEOUT(callbackRan, 1000);
    QCOMPARE(queuedSeenInCallback, 0);
    QCOMPARE(bytesSeenInCallback, qint64(0));
    QCOMPARE(spy.count(), 1);
    bridge.stop();
}

QTEST_MAIN(TestPlotBridge)
#include "tst_plot_bridge.moc"
