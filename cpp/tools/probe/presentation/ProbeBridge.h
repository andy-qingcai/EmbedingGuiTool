#pragma once

#include "tools/probe/application/Dtos.h"
#include "tools/probe/application/ProbeApi.h"

#include <QObject>

#include <deque>
#include <mutex>

class QTimer;

namespace egt::probe {

/// `ProbeListener` -> Qt signals, with a bounded queue in between.
///
/// Service callbacks only enqueue into a locked deque and return; a 40 ms
/// timer drains the queue on the GUI thread. On overflow the oldest log line
/// is dropped first, then the oldest event, so state snapshots survive a burst
/// of pyOCD/OpenOCD output.
class ProbeBridge : public QObject, public ProbeListener {
    Q_OBJECT
public:
    static constexpr int DefaultQueueSize = 512;
    static constexpr int DefaultFlushIntervalMs = 40;

    explicit ProbeBridge(QObject *parent = nullptr,
                         int queueSize = DefaultQueueSize,
                         int flushIntervalMs = DefaultFlushIntervalMs);
    ~ProbeBridge() override;

    void onSnapshot(const ProbeSnapshot &snapshot) override;
    void onLog(const ProbeLogEvent &event) override;

    int pending() const;
    int dropped() const;

    void start();
    void stop();

signals:
    void snapshotChanged(const egt::probe::ProbeSnapshot &snapshot);
    void logArrived(const egt::probe::ProbeLogEvent &event);
    void overflowNotice(int dropped);

private slots:
    void flush();

private:
    struct Item {
        enum class Kind { Snapshot, Log };
        Kind kind = Kind::Snapshot;
        ProbeSnapshot snapshot;
        ProbeLogEvent log;
    };

    void enqueue(Item item);
    void evictOne();

    mutable std::mutex m_mutex;
    std::deque<Item> m_events;
    int m_queueSize;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::probe
