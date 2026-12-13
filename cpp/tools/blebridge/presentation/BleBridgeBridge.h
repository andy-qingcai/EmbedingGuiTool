#pragma once

#include "tools/blebridge/application/BleBridgeApi.h"

#include <QObject>

#include <deque>
#include <functional>
#include <mutex>

class QTimer;

namespace egt::blebridge {

/// BleBridgeListener -> GUI-thread handler, with a bounded queue in between.
///
/// The listener contract says every callback runs on the bridge worker thread;
/// Qt widgets live on the GUI thread. `onSnapshot` only enqueues and returns.
/// A QTimer drains the queue on the GUI thread. Snapshots are complete states,
/// so a flush hands the newest one to the handler; older queued snapshots are
/// superseded, and only real queue pressure is reported as overflow.
class BleBridgeBridge : public QObject, public BleBridgeListener {
public:
    using SnapshotHandler = std::function<void(const BleBridgeSnapshotPtr &)>;
    using OverflowHandler = std::function<void(int)>;

    explicit BleBridgeBridge(QObject *parent = nullptr, int queueSize = 64,
                             int flushIntervalMs = 40);

    void setSnapshotHandler(SnapshotHandler handler);
    void setOverflowHandler(OverflowHandler handler);

    // ---- BleBridgeListener (called on the bridge worker thread) -------------
    void onSnapshot(const BleBridgeSnapshotPtr &snapshot) override;

    int pending() const;
    int dropped() const;

    /// Begin flushing on the GUI thread. Idempotent.
    void start();
    /// Stop flushing; queued snapshots stay put and no more handlers run.
    void stop();

private:
    void flush();

    mutable std::mutex m_mutex;
    std::deque<BleBridgeSnapshotPtr> m_events;
    int m_capacity = 64;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
    SnapshotHandler m_onSnapshot;
    OverflowHandler m_onOverflow;
};

} // namespace egt::blebridge
