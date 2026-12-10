#include "tools/heatmap/application/HeatmapSourceWorker.h"

#include <QMetaType>
#include <QTimer>

namespace egt::heatmap {
namespace {
constexpr int kMaxQueuedChunks = 256;
constexpr int kMaxQueuedBytes = 8 * 1024 * 1024;
constexpr int kMaxFramesPerDrain = 200;
} // namespace

HeatmapSourceWorker::HeatmapSourceWorker(egt::IRawSource *source, QString sessionId, QObject *parent)
    : QObject(parent), m_source(source), m_sessionId(std::move(sessionId))
{
    qRegisterMetaType<egt::heatmap::FrameData>("egt::heatmap::FrameData");
}

HeatmapSourceWorker::~HeatmapSourceWorker()
{
    detach();
}

void HeatmapSourceWorker::attach()
{
    if (m_source == nullptr || m_attached) {
        return;
    }
    m_attached = true;
    m_source->subscribe(this);
}

void HeatmapSourceWorker::detach()
{
    if (m_source != nullptr && m_attached) {
        m_source->unsubscribe(this);
        m_attached = false;
    }
}

void HeatmapSourceWorker::start()
{
    if (m_timer == nullptr) {
        m_timer = new QTimer(this);
        m_timer->setInterval(16);
        connect(m_timer, &QTimer::timeout, this, &HeatmapSourceWorker::drain);
    }
    m_timer->start();
}

void HeatmapSourceWorker::stop()
{
    if (m_timer != nullptr) {
        m_timer->stop();
    }
}

void HeatmapSourceWorker::setSpec(const FrameSpec &spec)
{
    m_decoder.setSpec(spec);
    m_frames = 0;
}

void HeatmapSourceWorker::onRawChunk(const egt::RawChunk &chunk)
{
    if (chunk.sessionId != m_sessionId || chunk.bytes.isEmpty()) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    if (m_queue.size() >= kMaxQueuedChunks || m_queuedBytes + chunk.bytes.size() > kMaxQueuedBytes) {
        const egt::RawChunk dropped = m_queue.dequeue();
        m_queuedBytes -= dropped.bytes.size();
        m_droppedBytes += static_cast<quint64>(dropped.bytes.size());
    }
    m_queue.enqueue(chunk);
    m_queuedBytes += chunk.bytes.size();
}

void HeatmapSourceWorker::drain()
{
    QQueue<egt::RawChunk> chunks;
    int queuedBytes = 0;
    {
        QMutexLocker locker(&m_mutex);
        chunks.swap(m_queue);
        queuedBytes = m_queuedBytes;
        m_queuedBytes = 0;
    }
    int emitted = 0;
    for (const egt::RawChunk &chunk : chunks) {
        const QList<FrameData> frames = m_decoder.feed(chunk.bytes, chunk.monotonicNs);
        for (const FrameData &frame : frames) {
            if (emitted++ >= kMaxFramesPerDrain) {
                break;
            }
            ++m_frames;
            emit frameReady(frame);
        }
    }
    emit sourceStatus(m_frames, m_decoder.skippedBytes(), m_decoder.badFrames(), queuedBytes);
}

} // namespace egt::heatmap
