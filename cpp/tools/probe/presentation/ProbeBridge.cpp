#include "tools/probe/presentation/ProbeBridge.h"

#include <QMetaType>
#include <QTimer>

#include <algorithm>

namespace egt::probe {

ProbeBridge::ProbeBridge(QObject *parent, int queueSize, int flushIntervalMs)
    : QObject(parent), m_queueSize(std::max(queueSize, 1))
{
    qRegisterMetaType<ProbeSnapshot>("egt::probe::ProbeSnapshot");
    qRegisterMetaType<ProbeLogEvent>("egt::probe::ProbeLogEvent");

    m_timer = new QTimer(this);
    m_timer->setInterval(std::max(flushIntervalMs, 1));
    connect(m_timer, &QTimer::timeout, this, &ProbeBridge::flush);
}

ProbeBridge::~ProbeBridge()
{
    stop();
}

void ProbeBridge::onSnapshot(const ProbeSnapshot &snapshot)
{
    Item item;
    item.kind = Item::Kind::Snapshot;
    item.snapshot = snapshot;
    enqueue(std::move(item));
}

void ProbeBridge::onLog(const ProbeLogEvent &event)
{
    Item item;
    item.kind = Item::Kind::Log;
    item.log = event;
    enqueue(std::move(item));
}

void ProbeBridge::enqueue(Item item)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_events.size()) >= m_queueSize) {
        evictOne();
    }
    m_events.push_back(std::move(item));
}

void ProbeBridge::evictOne()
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

int ProbeBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_events.size());
}

int ProbeBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void ProbeBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void ProbeBridge::stop()
{
    m_timer->stop();
}

void ProbeBridge::flush()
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

} // namespace egt::probe
