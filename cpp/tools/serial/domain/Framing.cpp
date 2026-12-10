#include "tools/serial/domain/Framing.h"

namespace egt::serial {

QList<QByteArray> LineFramer::defaultSeparators()
{
    return {QByteArrayLiteral("\n"), QByteArrayLiteral("\r\n"), QByteArrayLiteral("\r")};
}

LineFramer::LineFramer(QList<QByteArray> separators, int maxLineBytes)
    : m_separators(std::move(separators)), m_maxLineBytes(maxLineBytes)
{
}

QList<FramedRecord> ChunkFramer::feed(const QByteArray &chunk, qint64 timestampNs)
{
    if (chunk.isEmpty()) {
        return {};
    }
    return {FramedRecord{RecordKind::Data, chunk, timestampNs, false}};
}

QList<FramedRecord> LineFramer::feed(const QByteArray &chunk, qint64 timestampNs)
{
    if (chunk.isEmpty()) {
        return {};
    }
    m_buffer.append(chunk);
    m_arrivals.emplace_back(timestampNs, chunk.size());
    QList<FramedRecord> records = drainLines(false);
    records.append(forceSplit());
    return records;
}

QList<FramedRecord> LineFramer::flush()
{
    QList<FramedRecord> records = drainLines(true);
    if (!m_buffer.isEmpty()) {
        records.append(take(m_buffer.size(), RecordKind::Data, false));
    }
    return records;
}

void LineFramer::reset()
{
    m_buffer.clear();
    m_arrivals.clear();
}

FramedRecord LineFramer::take(int count, RecordKind kind, bool truncated)
{
    const qint64 timestampNs = m_arrivals.empty() ? 0 : m_arrivals.front().first;
    int remaining = count;
    while (remaining > 0 && !m_arrivals.empty()) {
        auto &arrival = m_arrivals.front();
        if (arrival.second <= remaining) {
            remaining -= arrival.second;
            m_arrivals.pop_front();
        } else {
            arrival.second -= remaining;
            remaining = 0;
        }
    }
    const QByteArray data = m_buffer.left(count);
    m_buffer.remove(0, count);
    return {kind, data, timestampNs, truncated};
}

bool LineFramer::findSeparator(int *position, QByteArray *separator) const
{
    int bestPosition = -1;
    QByteArray best;
    for (const QByteArray &candidate : m_separators) {
        const int found = m_buffer.indexOf(candidate);
        if (found < 0) {
            continue;
        }
        if (bestPosition < 0 || found < bestPosition
            || (found == bestPosition && candidate.size() > best.size())) {
            bestPosition = found;
            best = candidate;
        }
    }
    if (bestPosition < 0) {
        return false;
    }
    *position = bestPosition;
    *separator = best;
    return true;
}

bool LineFramer::holdsCarriageReturn(int position, const QByteArray &separator, bool final) const
{
    return !final && separator == QByteArrayLiteral("\r")
        && m_separators.contains(QByteArrayLiteral("\r\n"))
        && position == m_buffer.size() - 1;
}

QList<FramedRecord> LineFramer::drainLines(bool final)
{
    QList<FramedRecord> records;
    while (true) {
        int position = -1;
        QByteArray separator;
        if (!findSeparator(&position, &separator)) {
            return records;
        }
        if (holdsCarriageReturn(position, separator, final)) {
            return records;
        }
        records.append(take(position + separator.size(), RecordKind::Line, false));
    }
}

QList<FramedRecord> LineFramer::forceSplit()
{
    QList<FramedRecord> records;
    while (m_buffer.size() > m_maxLineBytes) {
        records.append(take(m_maxLineBytes, RecordKind::Data, true));
    }
    return records;
}

std::unique_ptr<Framer> createFramer(FramingMode mode)
{
    if (mode == FramingMode::Line) {
        return std::make_unique<LineFramer>();
    }
    return std::make_unique<ChunkFramer>();
}

} // namespace egt::serial
