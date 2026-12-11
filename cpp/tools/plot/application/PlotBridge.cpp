#include "tools/plot/application/PlotBridge.h"

#include <QMetaType>
#include <QTimer>

#include <algorithm>
#include <limits>

namespace egt::plot {

PlotBridge::PlotBridge(QObject *parent)
    : QObject(parent), m_timer(new QTimer(this))
{
    qRegisterMetaType<QList<egt::plot::SeriesBatch>>("QList<egt::plot::SeriesBatch>");
    m_timer->setInterval(kDrainIntervalMs);
    connect(m_timer, &QTimer::timeout, this, &PlotBridge::onTimeout);
}

PlotBridge::~PlotBridge()
{
    // Deliberately silent: a destructor must not emit a signal or invoke a
    // slot that may already be gone. stop() is the flushing path.
    m_timer->stop();
    QMutexLocker locker(&m_mutex);
    m_queue.clear();
    m_queuedBytes = 0;
    m_running = false;
}

qint64 PlotBridge::estimatedBytes(const SeriesBatch &batch)
{
    return static_cast<qint64>(batch.samples.size()) * kBytesPerSample
        + static_cast<qint64>(batch.anchors.size())
            * static_cast<qint64>(sizeof(TextAnchor));
}

int PlotBridge::queuedBatches() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<int>(m_queue.size());
}

qint64 PlotBridge::queuedBytes() const
{
    QMutexLocker locker(&m_mutex);
    return m_queuedBytes;
}

quint64 PlotBridge::droppedBatches() const
{
    QMutexLocker locker(&m_mutex);
    return m_droppedBatches;
}

quint64 PlotBridge::droppedSamples() const
{
    QMutexLocker locker(&m_mutex);
    return m_droppedSamples;
}

bool PlotBridge::isRunning() const
{
    QMutexLocker locker(&m_mutex);
    return m_running;
}

void PlotBridge::recordDrop(const SeriesBatch &batch)
{
    ++m_droppedBatches;
    m_droppedSamples += static_cast<quint64>(batch.samples.size());
    ++m_droppedSinceLast;
    m_gapPending = true;
}

void PlotBridge::submit(const QList<egt::plot::SeriesBatch> &batches)
{
    if (batches.isEmpty()) {
        return;
    }

    QMutexLocker locker(&m_mutex);
    for (const SeriesBatch &batch : batches) {
        const qint64 bytes = estimatedBytes(batch);
        if (bytes > kMaxQueuedBytes) {
            // It can never fit; do not evict healthy queued batches for it.
            recordDrop(batch);
            continue;
        }
        m_queue.enqueue(batch);
        m_queuedBytes += bytes;
        while (!m_queue.isEmpty()
               && (m_queue.size() > kMaxQueuedBatches || m_queuedBytes > kMaxQueuedBytes)) {
            const SeriesBatch dropped = m_queue.dequeue();
            m_queuedBytes -= estimatedBytes(dropped);
            recordDrop(dropped);
        }
    }
}

void PlotBridge::start()
{
    {
        QMutexLocker locker(&m_mutex);
        if (m_running) {
            return;
        }
        m_running = true;
    }
    m_timer->start();
}

void PlotBridge::stop()
{
    {
        QMutexLocker locker(&m_mutex);
        if (!m_running) {
            return;
        }
        m_running = false;
    }
    m_timer->stop();
    // Flush on the caller's thread, outside the lock (deliver() emits).
    deliver();
}

void PlotBridge::clear()
{
    QMutexLocker locker(&m_mutex);
    m_queue.clear();
    m_queuedBytes = 0;
    m_gapPending = true;
}

void PlotBridge::onTimeout()
{
    {
        QMutexLocker locker(&m_mutex);
        if (!m_running) {
            return;
        }
    }
    deliver();
}

PlotBridge::Snapshot PlotBridge::takePending()
{
    Snapshot snapshot;
    QMutexLocker locker(&m_mutex);
    if (m_queue.isEmpty() && m_droppedSinceLast == 0) {
        return snapshot;
    }

    snapshot.batches.reserve(m_queue.size());
    while (!m_queue.isEmpty()) {
        snapshot.batches.append(m_queue.dequeue());
    }
    m_queuedBytes = 0;
    snapshot.droppedSinceLast = m_droppedSinceLast;
    m_droppedSinceLast = 0;
    if (!snapshot.batches.isEmpty()) {
        snapshot.gap = m_gapPending;
        if (snapshot.gap) {
            m_gapPending = false;
        }
    }
    return snapshot;
}

void PlotBridge::deliver()
{
    Snapshot snapshot = takePending();
    if (snapshot.batches.isEmpty() && snapshot.droppedSinceLast == 0) {
        return;
    }

    if (snapshot.gap) {
        for (SeriesBatch &batch : snapshot.batches) {
            batch.gap = true;
        }
    }

    const auto dropped = static_cast<int>(std::min<quint64>(
        snapshot.droppedSinceLast,
        static_cast<quint64>(std::numeric_limits<int>::max())));
    emit batchesReady(snapshot.batches, dropped);
}

} // namespace egt::plot
