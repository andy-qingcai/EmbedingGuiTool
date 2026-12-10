#include "presentation/RttBridge.h"

#include <QMetaType>
#include <QTimer>

#include <algorithm>

namespace egt::rtt {

RttBridge::RttBridge(QObject *parent, int queueSize, int flushIntervalMs)
    : QObject(parent), m_queueSize(std::max(queueSize, 1))
{
    qRegisterMetaType<RttDataEvent>("egt::rtt::RttDataEvent");
    qRegisterMetaType<RttSnapshot>("egt::rtt::RttSnapshot");
    qRegisterMetaType<RttLogEvent>("egt::rtt::RttLogEvent");

    m_timer = new QTimer(this);
    m_timer->setInterval(std::max(flushIntervalMs, 1));
    connect(m_timer, &QTimer::timeout, this, &RttBridge::flush);
}

RttBridge::~RttBridge()
{
    stop();
}

void RttBridge::onData(const RttDataEvent &event)
{
    Item item;
    item.kind = Item::Kind::Data;
    item.data = event;
    enqueue(std::move(item));
}

void RttBridge::onSnapshot(const RttSnapshot &snapshot)
{
    Item item;
    item.kind = Item::Kind::Snapshot;
    item.snapshot = snapshot;
    enqueue(std::move(item));
}

void RttBridge::onStats(const RttSnapshot &snapshot)
{
    Item item;
    item.kind = Item::Kind::Stats;
    item.snapshot = snapshot;
    enqueue(std::move(item));
}

void RttBridge::onLog(const RttLogEvent &event)
{
    Item item;
    item.kind = Item::Kind::Log;
    item.log = event;
    enqueue(std::move(item));
}

void RttBridge::enqueue(Item item)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_events.size()) >= m_queueSize) {
        evictOne();
    }
    m_events.push_back(std::move(item));
}

void RttBridge::evictOne()
{
    // Make room: data first, then a log line, state only when nothing else is left.
    for (auto it = m_events.begin(); it != m_events.end(); ++it) {
        if (it->kind == Item::Kind::Data) {
            m_events.erase(it);
            ++m_dropped;
            return;
        }
    }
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

int RttBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_events.size());
}

int RttBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void RttBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void RttBridge::stop()
{
    m_timer->stop();
}

void RttBridge::flush()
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
        switch (item.kind) {
        case Item::Kind::Data:
            emit dataArrived(item.data);
            break;
        case Item::Kind::Snapshot:
            emit snapshotChanged(item.snapshot);
            break;
        case Item::Kind::Stats:
            emit statsUpdated(item.snapshot);
            break;
        case Item::Kind::Log:
            emit logArrived(item.log);
            break;
        }
    }
    if (dropped > 0) {
        emit overflowNotice(dropped);
    }
}

} // namespace egt::rtt
