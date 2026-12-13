#pragma once

#include "tools/qlog/domain/QlogDictionary.h"
#include "tools/qlog/domain/QlogFieldDecoder.h"
#include "tools/qlog/domain/QlogProtocol.h"

#include <QByteArray>
#include <QVector>

#include <optional>

namespace egt::qlog {

struct Record {
    Severity severity = Severity::Info;
    quint32 stringId = 0;
    /// True when the dictionary supplied a format text and the ARGS block
    /// matched it; `values` is valid then.
    bool decoded = false;
    QVector<Value> values;
    /// Raw ARGS, kept only when they could not be decoded (unknown ID or a
    /// mismatch); used for the hexadecimal fallback display.
    QByteArray rawArgs;
    std::optional<quint64> timestamp;
};

struct ParserStats {
    quint64 framesOk = 0;
    /// CRC mismatch, or a frame whose payload cannot hold the 4-byte ID.
    quint64 crcErrors = 0;
    /// Times the parser had to skip bytes to find / retry a frame boundary.
    quint64 resyncs = 0;
    /// Bytes skipped while resynchronising.
    quint64 bytesDropped = 0;
    /// Bytes left in the buffer by the last finish() call.
    quint64 truncatedTail = 0;
};

/// Incremental, resynchronising QuickLog stream decoder (wire format §3).
///
/// `feed` accepts arbitrary chunks (including half frames and noise) and
/// returns the records that became complete. A CRC failure drops one byte
/// after the sync word and searches again, so the damage stays local. The
/// buffer never holds more than one maximum-size frame plus the tail of the
/// current chunk; `maxRecordsPerFeed` bounds the result of a single call and
/// leaves further complete frames buffered for the next call (feed an empty
/// chunk to continue).
class StreamParser {
public:
    StreamParser(const Dictionary &dictionary, const ProtocolConfig &config,
                 int maxRecordsPerFeed = 4096);

    QVector<Record> feed(const QByteArray &chunk);
    /// Report the un-framed tail without consuming it; the parser stays usable.
    QByteArray finish(ParserStats *stats = nullptr);

    ParserStats stats() const;
    qsizetype bufferedBytes() const { return m_buffer.size(); }
    int maxRecordsPerFeed() const { return m_maxRecordsPerFeed; }
    void reset();

private:
    std::optional<Record> makeRecord(int header, const QByteArray &payload) const;
    int findSync(qsizetype from) const;

    const Dictionary *m_dictionary = nullptr;
    ProtocolConfig m_config;
    QByteArray m_buffer;
    ParserStats m_stats;
    int m_maxRecordsPerFeed = 4096;
};

} // namespace egt::qlog
