#include "tools/qlog/domain/QlogStreamParser.h"

#include <QtEndian>

#include <algorithm>

namespace egt::qlog {
namespace {

int byteAt(const QByteArray &buffer, int index)
{
    return int(static_cast<uchar>(buffer.at(index)));
}

} // namespace

StreamParser::StreamParser(const Dictionary &dictionary, const ProtocolConfig &config,
                           int maxRecordsPerFeed)
    : m_dictionary(&dictionary), m_config(config),
      m_maxRecordsPerFeed(std::max(maxRecordsPerFeed, 1))
{
}

void StreamParser::reset()
{
    m_buffer.clear();
    m_stats = ParserStats{};
}

ParserStats StreamParser::stats() const
{
    ParserStats result = m_stats;
    result.truncatedTail = quint64(m_buffer.size());
    return result;
}

int StreamParser::findSync(qsizetype from) const
{
    const qsizetype limit = m_buffer.size() - 1;
    for (qsizetype index = std::max<qsizetype>(from, 0); index < limit; ++index) {
        if (static_cast<uchar>(m_buffer.at(index)) == kSync0
            && static_cast<uchar>(m_buffer.at(index + 1)) == kSync1) {
            return int(index);
        }
    }
    return -1;
}

QVector<Record> StreamParser::feed(const QByteArray &chunk)
{
    if (!chunk.isEmpty()) {
        m_buffer.append(chunk);
    }
    QVector<Record> records;
    while (records.size() < m_maxRecordsPerFeed) {
        const int syncAt = findSync(0);
        if (syncAt < 0) {
            // No sync word. Everything but the last byte (which may be the
            // first half of one) is noise.
            const qsizetype drop = m_buffer.size() - 1;
            if (drop > 0) {
                m_buffer.remove(0, drop);
                m_stats.bytesDropped += quint64(drop);
                ++m_stats.resyncs;
            }
            break;
        }
        if (syncAt > 0) {
            m_buffer.remove(0, syncAt);
            m_stats.bytesDropped += quint64(syncAt);
            ++m_stats.resyncs;
        }

        // The buffer now starts with the sync word.
        if (m_buffer.size() < kSyncSize + 1) {
            break; // half packet: wait for the HDR
        }
        const int header = byteAt(m_buffer, kSyncSize);
        const int len0 = header & kLen0Mask;
        const bool extended = len0 == kLen0Ext;
        const int headerLength = kSyncSize + 1 + (extended ? 1 : 0);
        if (m_buffer.size() < headerLength) {
            break; // half packet: wait for EXTLEN
        }
        const int payloadLength = extended ? byteAt(m_buffer, kSyncSize + 1) : len0;
        const int total = headerLength + payloadLength + kCrcSize;
        if (m_buffer.size() < total) {
            break; // half packet: wait for the payload / CRC
        }

        const QByteArray body = m_buffer.mid(kSyncSize, headerLength - kSyncSize + payloadLength);
        const int crcAt = headerLength + payloadLength;
        const quint16 received = quint16(byteAt(m_buffer, crcAt))
            | quint16(quint16(byteAt(m_buffer, crcAt + 1)) << 8);
        if (payloadLength < kIdSize || crc16(body) != received) {
            // Wire format §3: resume at the byte after the sync word, which
            // keeps the rest of the stream searchable.
            ++m_stats.crcErrors;
            m_buffer.remove(0, 1);
            ++m_stats.bytesDropped;
            ++m_stats.resyncs;
            continue;
        }

        const QByteArray payload = m_buffer.mid(headerLength, payloadLength);
        if (std::optional<Record> record = makeRecord(header, payload)) {
            records.append(*record);
            ++m_stats.framesOk;
        }
        m_buffer.remove(0, total);
    }
    return records;
}

QByteArray StreamParser::finish(ParserStats *stats)
{
    const QByteArray tail = m_buffer;
    m_stats.truncatedTail = quint64(tail.size());
    if (stats != nullptr) {
        *stats = m_stats;
    }
    return tail;
}

std::optional<Record> StreamParser::makeRecord(int header, const QByteArray &payload) const
{
    Record record;
    record.severity = static_cast<Severity>((header >> kSevShift) & 0x03);
    record.stringId = qFromLittleEndian<quint32>(
        reinterpret_cast<const uchar *>(payload.constData()));
    QByteArray args = payload.mid(kIdSize);
    if (m_config.timestamp) {
        const int width = m_config.tsBytes;
        if (width > 0 && args.size() >= width) {
            const QByteArray tail = args.right(width);
            quint64 timestamp = 0;
            for (int index = width - 1; index >= 0; --index) {
                timestamp = (timestamp << 8) | quint64(static_cast<uchar>(tail.at(index)));
            }
            record.timestamp = timestamp;
            args.chop(width);
        }
        // A payload too short for the timestamp keeps all bytes as ARGS and
        // reports no timestamp (same rule as the reference decoder).
    }
    record.rawArgs = args;

    if (m_dictionary != nullptr) {
        const std::optional<QString> format = m_dictionary->textFor(record.stringId);
        if (format.has_value()) {
            try {
                record.values = decodePayload(*format, args, m_config);
                record.decoded = true;
                record.rawArgs.clear();
            } catch (const PayloadMismatch &) {
                record.decoded = false;
            }
        }
    }
    return record;
}

} // namespace egt::qlog
