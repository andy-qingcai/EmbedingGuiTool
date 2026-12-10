#pragma once

#include "application/RttFacade.h"

#include <QObject>

#include <deque>
#include <mutex>

class QTimer;

namespace egt::rtt {

/// ``RttListener`` -> Qt signals, with a bounded queue in between.
///
/// ``onData`` / ``onSnapshot`` / ``onStats`` / ``onLog`` only enqueue into a
/// bounded, locked deque and return at once. They are safe from any thread.
/// A 40 ms timer drains the queue on the GUI thread and emits the signals.
///
/// On overflow the oldest *data* event is dropped first (a terminal may lose a
/// line; the counters in the next snapshot still tell the truth), then a log
/// line; state snapshots go last so the controls never go stale.
class RttBridge : public QObject, public RttListener {
    Q_OBJECT
public:
    static constexpr int DefaultQueueSize = 1024;
    static constexpr int DefaultFlushIntervalMs = 40;

    explicit RttBridge(QObject *parent = nullptr,
                       int queueSize = DefaultQueueSize,
                       int flushIntervalMs = DefaultFlushIntervalMs);
    ~RttBridge() override;

    // ---- listener (worker thread; enqueue only) -----------------------------
    void onData(const RttDataEvent &event) override;
    void onSnapshot(const RttSnapshot &snapshot) override;
    void onStats(const RttSnapshot &snapshot) override;
    void onLog(const RttLogEvent &event) override;

    int pending() const;
    int dropped() const;

    void start();
    void stop();

signals:
    /// One RttDataEvent, in stream order; emitted on the GUI thread.
    void dataArrived(const egt::rtt::RttDataEvent &event);
    /// State, channels, control block or last error changed.
    void snapshotChanged(const egt::rtt::RttSnapshot &snapshot);
    /// Periodic counters refresh (a few hertz).
    void statsUpdated(const egt::rtt::RttSnapshot &snapshot);
    /// One RttLogEvent.
    void logArrived(const egt::rtt::RttLogEvent &event);
    /// Display events lost to queue overflow since the last drain.
    void overflowNotice(int dropped);

private slots:
    void flush();

private:
    struct Item {
        enum class Kind { Data, Snapshot, Stats, Log };
        Kind kind = Kind::Snapshot;
        RttDataEvent data;
        RttSnapshot snapshot;
        RttLogEvent log;
    };

    void enqueue(Item item);
    void evictOne();

    mutable std::mutex m_mutex;
    std::deque<Item> m_events;
    int m_queueSize;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::rtt
