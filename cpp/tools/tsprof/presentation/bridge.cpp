#include "tools/tsprof/presentation/bridge.h"

#include <QMutexLocker>

#include <algorithm>

namespace egt::tsprof {

TsprofBridge::TsprofBridge(QObject *parent, int queueCapacity, int flushIntervalMs)
    : QObject(parent), m_capacity(std::max(queueCapacity, 1))
{
    qRegisterMetaType<TsprofSnapshot>("egt::tsprof::TsprofSnapshot");
    m_timer.setInterval(std::max(flushIntervalMs, 1));
    m_timer.setTimerType(Qt::CoarseTimer);
    connect(&m_timer, &QTimer::timeout, this, &TsprofBridge::drain);
    m_timer.start();
}

TsprofBridge::~TsprofBridge() = default;

void TsprofBridge::onSnapshot(const TsprofSnapshot &snapshot)
{
    QMutexLocker<QMutex> locker(&m_mutex);
    if (int(m_pending.size()) >= m_capacity) {
        m_pending.dequeue();
        m_dropped += 1;
    }
    m_pending.enqueue(snapshot);
}

void TsprofBridge::stop()
{
    m_timer.stop();
    QMutexLocker<QMutex> locker(&m_mutex);
    m_pending.clear();
}

int TsprofBridge::pending() const
{
    QMutexLocker<QMutex> locker(&m_mutex);
    return int(m_pending.size());
}

int TsprofBridge::droppedCount() const
{
    QMutexLocker<QMutex> locker(&m_mutex);
    return m_dropped;
}

void TsprofBridge::drain()
{
    QQueue<TsprofSnapshot> batch;
    int dropped = 0;
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        batch.swap(m_pending);
        dropped = m_dropped;
        m_dropped = 0;
    }
    for (const TsprofSnapshot &snapshot : batch) {
        emit snapshotReady(snapshot);
    }
    if (dropped > 0) {
        emit snapshotsDropped(dropped);
    }
}

} // namespace egt::tsprof
