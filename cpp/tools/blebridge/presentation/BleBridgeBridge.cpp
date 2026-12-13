#include "tools/blebridge/presentation/BleBridgeBridge.h"

#include <QTimer>

#include <algorithm>
#include <utility>

namespace egt::blebridge {

BleBridgeBridge::BleBridgeBridge(QObject *parent, int queueSize, int flushIntervalMs)
    : QObject(parent), m_capacity(std::max(queueSize, 1))
{
    m_timer = new QTimer(this);
    m_timer->setInterval(std::max(flushIntervalMs, 1));
    connect(m_timer, &QTimer::timeout, this, &BleBridgeBridge::flush);
}

void BleBridgeBridge::setSnapshotHandler(SnapshotHandler handler)
{
    m_onSnapshot = std::move(handler);
}

void BleBridgeBridge::setOverflowHandler(OverflowHandler handler)
{
    m_onOverflow = std::move(handler);
}

void BleBridgeBridge::onSnapshot(const BleBridgeSnapshotPtr &snapshot)
{
    if (snapshot == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (int(m_events.size()) >= m_capacity) {
        m_events.pop_front(); // complete states: the oldest is superseded
        ++m_dropped;
    }
    m_events.push_back(snapshot);
}

int BleBridgeBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return int(m_events.size());
}

int BleBridgeBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void BleBridgeBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void BleBridgeBridge::stop()
{
    m_timer->stop();
}

void BleBridgeBridge::flush()
{
    std::deque<BleBridgeSnapshotPtr> events;
    int dropped = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        events.swap(m_events);
        dropped = m_dropped;
        m_dropped = 0;
    }
    // Every snapshot is the complete state; only the newest one matters.
    if (!events.empty() && m_onSnapshot) {
        m_onSnapshot(events.back());
    }
    if (dropped > 0 && m_onOverflow) {
        m_onOverflow(dropped);
    }
}

} // namespace egt::blebridge
