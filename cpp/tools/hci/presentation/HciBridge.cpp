#include "tools/hci/presentation/HciBridge.h"

#include <QTimer>

#include <algorithm>
#include <utility>

namespace egt::hci {

HciBridge::HciBridge(QObject *parent, int queueSize, int flushIntervalMs)
    : QObject(parent), m_capacity(std::max(queueSize, 1))
{
    m_timer = new QTimer(this);
    m_timer->setInterval(std::max(flushIntervalMs, 1));
    connect(m_timer, &QTimer::timeout, this, &HciBridge::flush);
}

void HciBridge::setSnapshotHandler(SnapshotHandler handler)
{
    m_onSnapshot = std::move(handler);
}

void HciBridge::setProgressHandler(SnapshotHandler handler)
{
    m_onProgress = std::move(handler);
}

void HciBridge::setOverflowHandler(OverflowHandler handler)
{
    m_onOverflow = std::move(handler);
}

void HciBridge::onSnapshot(const HciSnapshotPtr &snapshot)
{
    enqueue(Event{Event::Kind::Snapshot, snapshot});
}

void HciBridge::onProgress(const HciSnapshotPtr &snapshot)
{
    enqueue(Event{Event::Kind::Progress, snapshot});
}

void HciBridge::enqueue(Event event)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (int(m_events.size()) >= m_capacity) {
        evictOneLocked();
    }
    m_events.push_back(std::move(event));
}

void HciBridge::evictOneLocked()
{
    const auto progress = std::find_if(m_events.begin(), m_events.end(), [](const Event &event) {
        return event.kind == Event::Kind::Progress;
    });
    if (progress != m_events.end()) {
        m_events.erase(progress);
    } else {
        m_events.pop_front(); // nothing but state queued: oldest goes
    }
    ++m_dropped;
}

int HciBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return int(m_events.size());
}

int HciBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void HciBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void HciBridge::stop()
{
    m_timer->stop();
}

void HciBridge::flush()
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
            if (m_onSnapshot) {
                m_onSnapshot(event.snapshot);
            }
        } else if (m_onProgress) {
            m_onProgress(event.snapshot);
        }
    }
    if (dropped > 0 && m_onOverflow) {
        m_onOverflow(dropped);
    }
}

} // namespace egt::hci
