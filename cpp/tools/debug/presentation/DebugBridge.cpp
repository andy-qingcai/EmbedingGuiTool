#include "presentation/DebugBridge.h"

#include <QMetaType>
#include <QTimer>

#include <algorithm>

namespace egt::debug {

DebugBridge::DebugBridge(QObject *parent, int queueSize, int flushIntervalMs)
    : QObject(parent), m_queueSize(std::max(queueSize, 1))
{
    qRegisterMetaType<DebugSnapshot>("egt::debug::DebugSnapshot");
    qRegisterMetaType<DebugLogEvent>("egt::debug::DebugLogEvent");

    m_timer = new QTimer(this);
    m_timer->setInterval(std::max(flushIntervalMs, 1));
    connect(m_timer, &QTimer::timeout, this, &DebugBridge::flush);
}

DebugBridge::~DebugBridge()
{
    stop();
}

void DebugBridge::onSnapshot(const DebugSnapshot &snapshot)
{
    Item item;
    item.kind = Item::Kind::Snapshot;
    item.snapshot = snapshot;
    enqueue(std::move(item));
}

void DebugBridge::onLog(const DebugLogEvent &event)
{
    Item item;
    item.kind = Item::Kind::Log;
    item.log = event;
    enqueue(std::move(item));
}

void DebugBridge::enqueue(Item item)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_events.size()) >= m_queueSize) {
        evictOne();
    }
    m_events.push_back(std::move(item));
}

void DebugBridge::evictOne()
{
    for (auto it = m_events.begin(); it != m_events.end(); ++it) {
        if (it->kind == Item::Kind::Log) {
            m_events.erase(it);
            ++m_dropped;
            return;
        }
    }
    if (!m_events.empty()) {
        m_events.pop_front();
        ++m_dropped;
    }
}

int DebugBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_events.size());
}

int DebugBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void DebugBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void DebugBridge::stop()
{
    m_timer->stop();
}

void DebugBridge::flush()
{
    std::deque<Item> events;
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
    for (const Item &item : events) {
        if (item.kind == Item::Kind::Snapshot) {
            emit snapshotChanged(item.snapshot);
        } else {
            emit logArrived(item.log);
        }
    }
    if (dropped > 0) {
        emit overflowNotice(dropped);
    }
}

} // namespace egt::debug
