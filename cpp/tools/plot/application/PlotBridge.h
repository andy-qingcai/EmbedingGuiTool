#pragma once

#include "tools/plot/domain/Sample.h"

#include <QMutex>
#include <QObject>
#include <QQueue>

class QTimer;

namespace egt::plot {

/// Bounded hand-off from plot source workers to the GUI.
///
/// Thread contract
/// ---------------
/// - Construct, destroy, start() and stop() on the GUI thread (the thread the
///   object lives in). start() and stop() are idempotent.
/// - submit() is safe to call from any thread. It only appends to a
///   mutex-protected queue and never emits a signal. Workers may call it
///   directly or deliver it through a queued signal / invokeMethod.
/// - batchesReady() is emitted only from the bridge's thread: by the 40 ms
///   drain timer while running, or synchronously by stop() when it flushes.
///   No internal lock is held while the signal is emitted, so slots may call
///   back into the bridge (submit(), getters, stop()).
/// - The destructor stops the timer and silently discards queued batches.
///   Call stop() first when pending data must be delivered.
///
/// Bounds and drops
/// ----------------
/// At most kMaxQueuedBatches batches and kMaxQueuedBytes estimated sample
/// bytes (kBytesPerSample per sample) are retained. On overflow the oldest
/// queued batches are dropped. A single batch that alone exceeds the byte
/// cap is dropped immediately without evicting older queued batches. Drops
/// are counted and reported with the next batchesReady() emission.
///
/// Gap semantics
/// -------------
/// Any drop (overflow) marks the stream as discontinuous. Every batch in the
/// next non-empty emission is delivered with gap = true; a batch that already
/// carried gap = true keeps it. The pending flag is consumed once those
/// batches are delivered, so later batches keep their own flags. An emission
/// with no batches (notice only) does not consume the pending gap.
///
/// Stop / start
/// ------------
/// stop() stops the timer and flushes everything queued at that moment in one
/// emission, in queue order. Batches submitted after stop() stay queued
/// (still bounded) and are delivered after the next start(). Calling stop()
/// when already stopped is a no-op.
class PlotBridge : public QObject {
    Q_OBJECT
public:
    static constexpr int kDrainIntervalMs = 40;
    static constexpr int kMaxQueuedBatches = 512;
    static constexpr qint64 kMaxQueuedBytes = 16 * 1024 * 1024;
    static constexpr qint64 kBytesPerSample = 16;

    explicit PlotBridge(QObject *parent = nullptr);
    ~PlotBridge() override;

    /// Estimated bytes used by the byte bound and queuedBytes().
    static qint64 estimatedBytes(const SeriesBatch &batch);

    int queuedBatches() const;
    qint64 queuedBytes() const;
    quint64 droppedBatches() const;
    quint64 droppedSamples() const;
    bool isRunning() const;

public slots:
    /// Thread-safe. Queues a batch list for the next drain; an empty list is
    /// ignored. Queue order is preserved and never reordered.
    void submit(const QList<egt::plot::SeriesBatch> &batches);

    /// Idempotent. Starts the 40 ms drain timer.
    void start();

    /// Idempotent. Stops the timer and flushes the batches queued at this
    /// moment in one emission.
    void stop();

    /// Discard everything currently queued. Used when the pane freezes for
    /// analysis: batches produced before the freeze must not be replayed on
    /// resume, where they would append out of order.
    void clear();

signals:
    /// Emitted on the bridge's thread. batches are in submit order. batches
    /// may be empty only when droppedSinceLast > 0, which reports a drop that
    /// left nothing to deliver. droppedSinceLast is the number of batches
    /// discarded since the previous emission (clamped to int range).
    void batchesReady(const QList<egt::plot::SeriesBatch> &batches, int droppedSinceLast);

private:
    struct Snapshot {
        QList<SeriesBatch> batches;
        quint64 droppedSinceLast = 0;
        bool gap = false;
    };

    void onTimeout();
    Snapshot takePending();
    void deliver();
    void recordDrop(const SeriesBatch &batch); // call with m_mutex held

    mutable QMutex m_mutex;
    QQueue<SeriesBatch> m_queue;
    qint64 m_queuedBytes = 0;
    quint64 m_droppedBatches = 0;
    quint64 m_droppedSamples = 0;
    quint64 m_droppedSinceLast = 0;
    bool m_gapPending = false;
    bool m_running = false;
    QTimer *m_timer = nullptr;
};

} // namespace egt::plot
