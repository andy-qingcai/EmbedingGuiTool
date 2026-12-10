#include "tools/socket/presentation/bridge.h"

#include <QMetaType>
#include <QTimer>

#include <stdexcept>

namespace egt::socket {

SocketBridge::SocketBridge(int queueSize, int flushIntervalMs, QObject *parent)
    : QObject(parent), m_capacity(queueSize)
{
    if (m_capacity < 1) {
        throw std::invalid_argument("queue_size must be >= 1");
    }
    if (flushIntervalMs < 1) {
        throw std::invalid_argument("flush_interval_ms must be >= 1");
    }
    qRegisterMetaType<egt::socket::NetMessage>("egt::socket::NetMessage");
    qRegisterMetaType<egt::socket::NetSnapshot>("egt::socket::NetSnapshot");
    m_timer = new QTimer(this);
    m_timer->setInterval(flushIntervalMs);
    connect(m_timer, &QTimer::timeout, this, &SocketBridge::flush);
}

void SocketBridge::onMessage(const NetMessage &message)
{
    Event event;
    event.kind = Event::Kind::Message;
    event.message = message;
    enqueue(event);
}

void SocketBridge::onSnapshot(const NetSnapshot &snapshot)
{
    Event event;
    event.kind = Event::Kind::Snapshot;
    event.snapshot = snapshot;
    enqueue(event);
}

void SocketBridge::enqueue(const Event &event)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_events.size()) >= m_capacity) {
        evictOne();
    }
    m_events.push_back(event);
}

void SocketBridge::evictOne()
{
    for (auto it = m_events.begin(); it != m_events.end(); ++it) {
        if (it->kind == Event::Kind::Message) {
            m_events.erase(it);
            ++m_dropped;
            return;
        }
    }
    m_events.pop_front(); // only state queued: the oldest goes
    ++m_dropped;
}

int SocketBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_events.size());
}

int SocketBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void SocketBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void SocketBridge::stop()
{
    m_timer->stop();
}

void SocketBridge::flush()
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
        if (event.kind == Event::Kind::Message) {
            emit messageReady(event.message);
        } else {
            emit snapshotChanged(event.snapshot);
        }
    }
    if (dropped > 0) {
        emit overflowNotice(dropped);
    }
}

} // namespace egt::socket
