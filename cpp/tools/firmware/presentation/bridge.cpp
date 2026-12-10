#include "tools/firmware/presentation/bridge.h"

#include <QMutexLocker>

namespace egt::firmware {

FirmwareBridge::FirmwareBridge(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<FirmwareSnapshot>("egt::firmware::FirmwareSnapshot");
    m_timer.setInterval(40);
    m_timer.setTimerType(Qt::CoarseTimer);
    connect(&m_timer, &QTimer::timeout, this, &FirmwareBridge::drain);
    m_timer.start();
}

FirmwareBridge::~FirmwareBridge() = default;

void FirmwareBridge::onSnapshot(const FirmwareSnapshot &snapshot)
{
    QMutexLocker<QMutex> locker(&m_mutex);
    if (m_pending.size() >= kQueueCapacity) {
        m_pending.dequeue();
        m_dropped += 1;
    }
    m_pending.enqueue(snapshot);
}

void FirmwareBridge::stop()
{
    m_timer.stop();
    QMutexLocker<QMutex> locker(&m_mutex);
    m_pending.clear();
}

int FirmwareBridge::droppedCount() const
{
    QMutexLocker<QMutex> locker(&m_mutex);
    return m_dropped;
}

void FirmwareBridge::drain()
{
    QQueue<FirmwareSnapshot> batch;
    int dropped = 0;
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        batch.swap(m_pending);
        dropped = m_dropped;
        m_dropped = 0;
    }
    for (const FirmwareSnapshot &snapshot : batch) {
        emit snapshotReady(snapshot);
    }
    if (dropped > 0) {
        emit snapshotsDropped(dropped);
    }
}

} // namespace egt::firmware
