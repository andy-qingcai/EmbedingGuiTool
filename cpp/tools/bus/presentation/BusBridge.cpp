#include "tools/bus/presentation/BusBridge.h"

#include <QMutexLocker>

#include <algorithm>
#include <utility>

namespace egt::bus {

BusBridge::BusBridge(QObject *parent, int queueCapacity, int flushIntervalMs)
    : QObject(parent), m_capacity(std::max(queueCapacity, 1))
{
    m_timer.setInterval(std::max(flushIntervalMs, 1));
    connect(&m_timer, &QTimer::timeout, this, &BusBridge::drain);
}

BusBridge::~BusBridge()
{
    stop();
}

void BusBridge::onSnapshot(const BusSnapshotPtr &snapshot)
{
    QMutexLocker<QMutex> locker(&m_mutex);
    if (int(m_pending.size()) >= m_capacity) {
        m_pending.dequeue();
        ++m_dropped;
    }
    m_pending.enqueue(snapshot);
}

void BusBridge::start()
{
    if (!m_timer.isActive()) {
        m_timer.start();
    }
}

void BusBridge::stop()
{
    m_timer.stop();
}

int BusBridge::pending() const
{
    QMutexLocker<QMutex> locker(&m_mutex);
    return int(m_pending.size());
}

int BusBridge::droppedCount() const
{
    QMutexLocker<QMutex> locker(&m_mutex);
    return m_dropped;
}

void BusBridge::drain()
{
    QQueue<BusSnapshotPtr> snapshots;
    int dropped = 0;
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        snapshots.swap(m_pending);
        dropped = m_dropped;
        m_dropped = 0;
    }
    while (!snapshots.isEmpty()) {
        const BusSnapshotPtr snapshot = snapshots.dequeue();
        if (snapshot) {
            emit snapshotReady(snapshot);
        }
    }
    if (dropped > 0) {
        emit snapshotsDropped(dropped);
    }
}

} // namespace egt::bus
