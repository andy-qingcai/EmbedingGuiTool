#pragma once

#include "tools/socket/application/dtos.h"
#include "tools/socket/application/facade.h"

#include <QObject>
#include <QString>

#include <deque>
#include <mutex>

class QTimer;

namespace egt::socket {

/// Display stage, segment 2: socket-worker thread -> GUI-thread bridge.
///
/// The runtime calls listeners on its own thread; widgets live on the GUI
/// thread. The bridge only enqueues into a bounded, locked queue in
/// `onMessage` / `onSnapshot`, and a QTimer drains it in order on the GUI
/// thread, emitting `messageReady` / `snapshotChanged`.
///
/// On overflow the oldest *message* is sacrificed first; a snapshot carries the
/// state and error the controls need, so it is evicted only when nothing else
/// is queued. The loss is counted and reported through `overflowNotice`.
class SocketBridge : public QObject, public NetListener {
    Q_OBJECT
public:
    explicit SocketBridge(int queueSize = 256, int flushIntervalMs = 40,
                          QObject *parent = nullptr);

    // ---- NetListener (worker thread; enqueue only) -------------------------------
    void onMessage(const NetMessage &message) override;
    void onSnapshot(const NetSnapshot &snapshot) override;

    int pending() const;
    int dropped() const;

    /// Begin flushing on the GUI thread. Idempotent.
    void start();

    /// Stop flushing; queued events stay put and no more signals are emitted.
    void stop();

signals:
    void messageReady(const egt::socket::NetMessage &message);
    void snapshotChanged(const egt::socket::NetSnapshot &snapshot);
    void overflowNotice(int dropped);

private slots:
    void flush();

private:
    struct Event {
        enum class Kind { Message, Snapshot };
        Kind kind = Kind::Snapshot;
        NetMessage message;
        NetSnapshot snapshot;
    };

    void enqueue(const Event &event);
    void evictOne(); // caller holds m_mutex

    mutable std::mutex m_mutex;
    std::deque<Event> m_events;
    int m_capacity;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::socket

Q_DECLARE_METATYPE(egt::socket::NetMessage)
Q_DECLARE_METATYPE(egt::socket::NetSnapshot)
