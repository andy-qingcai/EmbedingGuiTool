#include "tools/modbus/presentation/bridge.h"

#include <QMetaType>
#include <QTimer>

#include <stdexcept>

namespace egt::modbus {

ModbusBridge::ModbusBridge(int queueSize, int flushIntervalMs, QObject *parent)
    : QObject(parent), m_capacity(queueSize)
{
    if (m_capacity < 1) {
        throw std::invalid_argument("queue_size must be >= 1");
    }
    if (flushIntervalMs < 1) {
        throw std::invalid_argument("flush_interval_ms must be >= 1");
    }
    qRegisterMetaType<egt::modbus::ModbusSnapshot>("egt::modbus::ModbusSnapshot");
    qRegisterMetaType<egt::modbus::ModbusLogEvent>("egt::modbus::ModbusLogEvent");
    m_timer = new QTimer(this);
    m_timer->setInterval(flushIntervalMs);
    connect(m_timer, &QTimer::timeout, this, &ModbusBridge::flush);
}

void ModbusBridge::onSnapshot(const ModbusSnapshot &snapshot)
{
    Event event;
    event.kind = Event::Kind::Snapshot;
    event.snapshot = snapshot;
    enqueue(event);
}

void ModbusBridge::onLog(const ModbusLogEvent &log)
{
    Event event;
    event.kind = Event::Kind::Log;
    event.log = log;
    enqueue(event);
}

void ModbusBridge::enqueue(const Event &event)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_events.size()) >= m_capacity) {
        evictOne();
    }
    m_events.push_back(event);
}

void ModbusBridge::evictOne()
{
    for (auto it = m_events.begin(); it != m_events.end(); ++it) {
        if (it->kind == Event::Kind::Log) {
            m_events.erase(it);
            ++m_dropped;
            return;
        }
    }
    m_events.pop_front();
    ++m_dropped;
}

int ModbusBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_events.size());
}

int ModbusBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void ModbusBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void ModbusBridge::stop()
{
    m_timer->stop();
}

void ModbusBridge::flush()
{
    std::deque<Event> events;
    int dropped = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        events.swap(m_events);
        dropped = m_dropped;
        m_dropped = 0;
    }
    if (events.empty() && dropped == 0) {
        return;
    }
    for (const Event &event : events) {
        if (event.kind == Event::Kind::Snapshot) {
            emit snapshotChanged(event.snapshot);
        } else {
            emit logReady(event.log);
        }
    }
    if (dropped > 0) {
        emit overflowNotice(dropped);
    }
}

} // namespace egt::modbus
