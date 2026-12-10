#pragma once

#include "tools/hci/application/HciApi.h"

#include <QObject>

#include <deque>
#include <functional>
#include <mutex>

class QTimer;

namespace egt::hci {

/// HciListener -> GUI-thread handlers, with a bounded queue in between.
///
/// The listener contract says every callback runs on the hci worker thread;
/// Qt widgets live on the GUI thread. `onSnapshot` / `onProgress` only enqueue
/// into a bounded, locked deque and return at once. A QTimer drains the queue
/// on the GUI thread and calls the handlers.
///
/// On overflow the oldest *progress* event goes first (the next one carries a
/// newer count anyway); a snapshot is only dropped when nothing else is queued,
/// and the overflow handler then says how many events were lost.
class HciBridge : public QObject, public HciListener {
    Q_OBJECT
public:
    using SnapshotHandler = std::function<void(const HciSnapshotPtr &)>;
    using OverflowHandler = std::function<void(int)>;

    explicit HciBridge(QObject *parent = nullptr, int queueSize = 256,
                       int flushIntervalMs = 40);

    void setSnapshotHandler(SnapshotHandler handler);
    void setProgressHandler(SnapshotHandler handler);
    void setOverflowHandler(OverflowHandler handler);

    // ---- HciListener (called on the hci worker thread; enqueue only) --------
    void onSnapshot(const HciSnapshotPtr &snapshot) override;
    void onProgress(const HciSnapshotPtr &snapshot) override;

    int pending() const;
    int dropped() const;

    /// Begin flushing on the GUI thread. Idempotent.
    void start();
    /// Stop flushing; queued events stay put and no more handlers run.
    void stop();

private slots:
    void flush();

private:
    struct Event {
        enum class Kind { Snapshot, Progress };
        Kind kind = Kind::Snapshot;
        HciSnapshotPtr snapshot;
    };

    void enqueue(Event event);
    /// Make room: the oldest progress update goes first, state only if it must.
    void evictOneLocked();

    mutable std::mutex m_mutex;
    std::deque<Event> m_events;
    int m_capacity = 256;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
    SnapshotHandler m_onSnapshot;
    SnapshotHandler m_onProgress;
    OverflowHandler m_onOverflow;
};

} // namespace egt::hci
