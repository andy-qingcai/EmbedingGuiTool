#include "tools/plot/application/PlotSourceWorker.h"

#include "tools/plot/domain/LineParser.h"
#include "tools/plot/domain/ParserSpec.h"

#include <QMap>
#include <QMetaType>
#include <QTimer>

#include <algorithm>

namespace egt::plot {
namespace {
constexpr int kMaxQueuedChunks = 256;
constexpr int kMaxQueuedBytes = 8 * 1024 * 1024;
constexpr int kMaxTextBuffer = 1024 * 1024;
constexpr int kMaxLinesPerDrain = 4000;
} // namespace

PlotSourceWorker::PlotSourceWorker(egt::IRawSource *source, QString sessionId, QObject *parent)
    : QObject(parent), m_source(source), m_sessionId(std::move(sessionId))
{
    qRegisterMetaType<QList<egt::plot::SeriesBatch>>("QList<egt::plot::SeriesBatch>");
}

PlotSourceWorker::~PlotSourceWorker()
{
    detach();
}

void PlotSourceWorker::attach()
{
    if (m_source == nullptr || m_attached) {
        return;
    }
    m_attached = true;
    m_source->subscribe(this);
}

void PlotSourceWorker::detach()
{
    if (m_source != nullptr && m_attached) {
        m_source->unsubscribe(this);
        m_attached = false;
    }
}

void PlotSourceWorker::start()
{
    if (m_timer == nullptr) {
        m_timer = new QTimer(this);
        m_timer->setInterval(16);
        connect(m_timer, &QTimer::timeout, this, &PlotSourceWorker::drain);
    }
    m_timer->start();
}

void PlotSourceWorker::stop()
{
    if (m_timer != nullptr) {
        m_timer->stop();
    }
}

void PlotSourceWorker::setSpec(const ParserSpec &spec)
{
    m_spec = spec;
    m_seriesByName.clear();
    m_seriesNames.clear();
    m_nextSeries = 0;
    m_rowIndex = 0;
    m_textBuffer.clear();
}

void PlotSourceWorker::setPaused(bool paused)
{
    if (m_paused.exchange(paused) == paused) {
        return;
    }
    m_gapPending.store(true);
    if (!paused) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    while (!m_queue.isEmpty()) {
        const egt::RawChunk dropped = m_queue.dequeue();
        m_droppedBytes += static_cast<quint64>(dropped.bytes.size());
    }
    m_queuedBytes = 0;
    m_textBuffer.clear();
}

void PlotSourceWorker::onRawChunk(const egt::RawChunk &chunk)
{
    if (chunk.sessionId != m_sessionId || chunk.bytes.isEmpty()) {
        return;
    }
    if (m_paused.load()) {
        // The display is frozen for analysis. Keep the capture path untouched
        // (the producer owns it) and account for what the plot did not see.
        QMutexLocker locker(&m_mutex);
        m_droppedBytes += static_cast<quint64>(chunk.bytes.size());
        m_gapPending.store(true);
        return;
    }
    if (chunk.gap) {
        m_gapPending.store(true);
    }
    QMutexLocker locker(&m_mutex);
    if (m_queue.size() >= kMaxQueuedChunks || m_queuedBytes + chunk.bytes.size() > kMaxQueuedBytes) {
        const egt::RawChunk dropped = m_queue.dequeue();
        m_queuedBytes -= dropped.bytes.size();
        m_droppedBytes += static_cast<quint64>(dropped.bytes.size());
        m_gapPending.store(true);
    }
    m_queue.enqueue(chunk);
    m_queuedBytes += chunk.bytes.size();
}

void PlotSourceWorker::drain()
{
    QQueue<egt::RawChunk> chunks;
    int queuedBytes = 0;
    quint64 dropped = 0;
    {
        QMutexLocker locker(&m_mutex);
        chunks.swap(m_queue);
        queuedBytes = m_queuedBytes;
        m_queuedBytes = 0;
        dropped = m_droppedBytes;
    }
    if (m_paused.load()) {
        for (const egt::RawChunk &chunk : chunks) {
            m_droppedBytes += static_cast<quint64>(chunk.bytes.size());
        }
        m_gapPending.store(true);
        return;
    }
    if (chunks.isEmpty()) {
        // No new bytes: do not churn the GUI label at 60 Hz just to say
        // nothing changed. The last status remains valid.
        return;
    }
    const bool batchGap = m_gapPending.exchange(false);

    QMap<int, QList<Sample>> series;
    QList<TextAnchor> anchors;
    int lines = 0;
    for (const egt::RawChunk &chunk : chunks) {
        ++m_chunks;
        m_textBuffer.append(chunk.bytes);
        if (m_textBuffer.size() > kMaxTextBuffer) {
            const int excess = m_textBuffer.size() - kMaxTextBuffer;
            m_textBuffer.remove(0, excess);
            m_droppedBytes += static_cast<quint64>(excess);
            m_gapPending.store(true);
        }
        int start = 0;
        while (true) {
            const int newline = m_textBuffer.indexOf('\n', start);
            if (newline < 0) {
                break;
            }
            if (lines++ >= kMaxLinesPerDrain) {
                break;
            }
            const QByteArray line = m_textBuffer.mid(start, newline - start).trimmed();
            start = newline + 1;
            const CaptureLine capture = splitCapturePrefix(line);
            if (capture.isCapture && !capture.received) {
                continue;
            }
            const ParsedRow row = parseRow(capture.text, m_spec, m_rowIndex);
            if (!row.values.isEmpty()) {
                anchors.append(TextAnchor{row.x, chunk.monotonicNs});
                for (const auto &entry : row.values) {
                    int index = m_seriesByName.value(entry.first, -1);
                    if (index < 0 && m_nextSeries < 8) {
                        index = m_nextSeries++;
                        m_seriesByName.insert(entry.first, index);
                        m_seriesNames.insert(index, entry.first);
                    }
                    if (index >= 0) {
                        series[index].append(Sample{row.x, entry.second});
                        ++m_points;
                    }
                }
            }
            ++m_rowIndex;
        }
        m_textBuffer.remove(0, start);
    }
    if (m_textBuffer.size() > kMaxTextBuffer) {
        const int excess = m_textBuffer.size() - kMaxTextBuffer;
        m_textBuffer.remove(0, excess);
        m_droppedBytes += static_cast<quint64>(excess);
    }

    QList<SeriesBatch> batches;
    for (auto it = series.cbegin(); it != series.cend(); ++it) {
        if (!it.value().isEmpty()) {
            SeriesBatch batch{it.key(), it.value(),
                              m_seriesNames.value(it.key(),
                                                  QStringLiteral("ch%1").arg(it.key() + 1)),
                              m_sessionId};
            batch.gap = batchGap;
            batches.append(batch);
        }
    }
    if (!batches.isEmpty()) {
        batches.first().anchors = anchors;
        emit batchReady(batches);
    }
    emit sourceStatus(m_chunks, m_points, m_droppedBytes, queuedBytes);
}

} // namespace egt::plot
