#pragma once

#include "application/DebugFacade.h"

#include <QObject>

#include <deque>
#include <mutex>

class QTimer;

namespace egt::debug {

/// ``DebugListener`` -> Qt signals, with a bounded queue in between.
///
/// ``onSnapshot`` / ``onLog`` only enqueue into a locked deque and return.
/// A 40 ms timer drains the queue on the GUI thread and emits the signals.
/// On overflow the oldest log line is dropped first, then the oldest event;
/// state snapshots therefore survive a burst of monitor output.
class DebugBridge : public QObject, public DebugListener {
    Q_OBJECT
public:
    static constexpr int DefaultQueueSize = 512;
    static constexpr int DefaultFlushIntervalMs = 40;

    explicit DebugBridge(QObject *parent = nullptr,
                         int queueSize = DefaultQueueSize,
                         int flushIntervalMs = DefaultFlushIntervalMs);
    ~DebugBridge() override;

    void onSnapshot(const DebugSnapshot &snapshot) override;
    void onLog(const DebugLogEvent &event) override;

    int pending() const;
    int dropped() const;

    void start();
    void stop();

signals:
    void snapshotChanged(const egt::debug::DebugSnapshot &snapshot);
    void logArrived(const egt::debug::DebugLogEvent &event);
    void overflowNotice(int dropped);

private slots:
    void flush();

private:
    struct Item {
        enum class Kind { Snapshot, Log };
        Kind kind = Kind::Snapshot;
        DebugSnapshot snapshot;
        DebugLogEvent log;
    };

    void enqueue(Item item);
    void evictOne();

    mutable std::mutex m_mutex;
    std::deque<Item> m_events;
    int m_queueSize;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::debug
