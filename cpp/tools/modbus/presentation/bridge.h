#pragma once

#include "tools/modbus/application/dtos.h"
#include "tools/modbus/application/facade.h"

#include <QObject>

#include <deque>
#include <mutex>

class QTimer;

namespace egt::modbus {

/// modbus-worker thread -> GUI thread bridge.
///
/// Listener callbacks only enqueue into a bounded, locked queue; a QTimer
/// drains it in order on the GUI thread. On overflow the oldest log line is
/// sacrificed first; a snapshot carries the state every control needs and is
/// evicted only when nothing else is queued.
class ModbusBridge : public QObject, public ModbusListener {
    Q_OBJECT
public:
    explicit ModbusBridge(int queueSize = 256, int flushIntervalMs = 40,
                          QObject *parent = nullptr);

    // ---- ModbusListener (worker thread; enqueue only) --------------------------
    void onSnapshot(const ModbusSnapshot &snapshot) override;
    void onLog(const ModbusLogEvent &event) override;

    int pending() const;
    int dropped() const;

    void start();
    void stop();

signals:
    void snapshotChanged(const egt::modbus::ModbusSnapshot &snapshot);
    void logReady(const egt::modbus::ModbusLogEvent &event);
    void overflowNotice(int dropped);

private slots:
    void flush();

private:
    struct Event {
        enum class Kind { Snapshot, Log };
        Kind kind = Kind::Snapshot;
        ModbusSnapshot snapshot;
        ModbusLogEvent log;
    };

    void enqueue(const Event &event);
    void evictOne(); // caller holds m_mutex

    mutable std::mutex m_mutex;
    std::deque<Event> m_events;
    int m_capacity;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::modbus
