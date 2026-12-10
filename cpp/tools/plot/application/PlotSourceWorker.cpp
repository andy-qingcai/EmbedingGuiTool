#include "tools/plot/application/PlotSourceWorker.h"

#include "tools/plot/domain/LineParser.h"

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

void PlotSourceWorker::onRawChunk(const egt::RawChunk &chunk)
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
    if (chunks.isEmpty()) {
        emit sourceStatus(m_chunks, m_points, dropped, queuedBytes);
        return;
    }

    QMap<int, QList<Sample>> series;
    int lines = 0;
    for (const egt::RawChunk &chunk : chunks) {
        ++m_chunks;
        m_textBuffer.append(chunk.bytes);
        if (m_textBuffer.size() > kMaxTextBuffer) {
            const int excess = m_textBuffer.size() - kMaxTextBuffer;
            m_textBuffer.remove(0, excess);
            m_droppedBytes += static_cast<quint64>(excess);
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
            const QMap<QString, double> pairs = parseKeyValues(capture.text);
            if (!pairs.isEmpty()) {
                const double x = pairs.value(QStringLiteral("t"),
                                             pairs.value(QStringLiteral("time"),
                                                         pairs.value(QStringLiteral("x"),
                                                                     m_rowIndex)));
                for (auto pair = pairs.cbegin(); pair != pairs.cend(); ++pair) {
                    if (pair.key() == QStringLiteral("t") || pair.key() == QStringLiteral("time")
                        || pair.key() == QStringLiteral("x")) {
                        continue;
                    }
                    int index = m_seriesByName.value(pair.key(), -1);
                    if (index < 0 && m_nextSeries < 8) {
                        index = m_nextSeries++;
                        m_seriesByName.insert(pair.key(), index);
                    }
                    if (index >= 0) {
                        series[index].append(Sample{x, pair.value()});
                        ++m_points;
                    }
                }
                ++m_rowIndex;
                continue;
            }
            const QList<double> columns = parseNumberColumns(capture.text);
            if (columns.size() < 2) {
                continue;
            }
            const double x = columns.first();
            for (int index = 1; index < columns.size() && index <= 8; ++index) {
                series[index - 1].append(Sample{x, columns[index]});
                ++m_points;
            }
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
            batches.append(SeriesBatch{it.key(), it.value()});
        }
    }
    if (!batches.isEmpty()) {
        emit batchReady(batches);
    }
    emit sourceStatus(m_chunks, m_points, m_droppedBytes, queuedBytes);
}

} // namespace egt::plot
