#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

namespace egt::hci {

/// The btsnoop container: file header and records.
///
/// Layout (all fields big-endian):
///     magic "btsnoop\0" | version (uint32) | datalink (uint32)
///     [optional 8-byte timestamp of the log]
/// and each record:
///     original_length | included_length | flags | cumulative_drops | timestamp
///
/// Timestamps count microseconds since year 0 ("ISO time"); kYearZeroToUnixUs
/// turns them into Unix microseconds.
///
/// Damage is reported, never hidden: a bad file header makes the parse fail;
/// a damaged record ends the parse, keeps everything read before it, and the
/// log's error() says which record and byte offset was wrong. Payloads stay in
/// the one QByteArray; the log stores offsets, not a buffer per packet.

inline constexpr int kFileHeaderBytes = 16;
inline constexpr int kIsoTimeBytes = 8;
inline constexpr int kRecordHeaderBytes = 24;
inline constexpr int kMaxRecordBytes = 1 << 20;
inline constexpr quint32 kSupportedVersion = 1;
inline constexpr quint32 kDatalinkH4 = 1002;
inline constexpr quint64 kYearZeroToUnixUs = Q_UINT64_C(0x00DCDDB30F2F8000);

/// Flags bit 0: 1 = sent (host -> controller), 0 = received.
inline constexpr quint32 kFlagSent = 0x01;
/// Flags bit 1: a command or event (as opposed to ACL/SCO/ISO data).
inline constexpr quint32 kFlagCommandOrEvent = 0x02;
inline constexpr quint32 kKnownFlags = kFlagSent | kFlagCommandOrEvent;

/// A btsnoop timestamp as Unix microseconds.
qint64 toUnixUs(quint64 timestampUs);

struct BtsnoopHeader {
    quint32 version = 0;
    quint32 datalink = 0;
    /// The optional header timestamp (microseconds since year 0).
    std::optional<quint64> isoTimestampUs;

    bool isH4() const { return datalink == kDatalinkH4; }
    QString datalinkText() const;
    std::optional<qint64> isoTimestampUnixUs() const;
};

struct BtsnoopStats {
    int total = 0;
    int commands = 0;
    int events = 0;
    int acl = 0;
    int sco = 0;
    int iso = 0;
    int unknown = 0;
    /// The highest cumulative drop count seen.
    quint32 drops = 0;
    /// Unix microseconds of the first and last record.
    std::optional<qint64> firstTimestampUs;
    std::optional<qint64> lastTimestampUs;
};

struct BtsnoopRecord {
    int index = 0;
    quint64 timestampUs = 0;
    quint32 originalLength = 0;
    quint32 includedLength = 0;
    quint32 flags = 0;
    quint32 cumulativeDrops = 0;
    /// The included bytes, starting with the H4 packet type when there is one.
    QByteArray payload;

    qint64 unixTimestampUs() const { return toUnixUs(timestampUs); }
    bool sent() const { return (flags & kFlagSent) != 0; }
    bool commandOrEvent() const { return (flags & kFlagCommandOrEvent) != 0; }
    std::optional<quint8> packetType() const;
};

struct BtsnoopParseResult;

class BtsnoopLog {
public:
    BtsnoopLog() = default;

    int size() const { return int(m_offsets.size()); }
    bool isEmpty() const { return m_offsets.isEmpty(); }
    const BtsnoopHeader &header() const { return m_header; }
    const BtsnoopStats &stats() const { return m_stats; }
    /// Why the parse stopped early; empty when the whole file was read.
    const QString &error() const { return m_error; }
    bool truncated() const { return !m_error.isEmpty(); }

    std::optional<BtsnoopRecord> record(int index) const;
    /// Source file name for a record merged from a folder load.
    QString sourceFile(int index) const;
    /// Append another parsed log, labelling its records with `fileName`.
    /// Used by folder imports; payloads are copied into this log's buffer.
    void appendLog(const BtsnoopLog &other, const QString &fileName);
    /// The H4 type byte of record `index` without materialising the payload.
    std::optional<quint8> packetType(int index) const;
    quint32 flags(int index) const;
    bool sent(int index) const;
    quint64 timestampUs(int index) const;

private:
    friend BtsnoopParseResult parseBtsnoop(const QByteArray &data,
                                           const std::function<bool(int, qint64)> &progress,
                                           int progressEvery);

    BtsnoopHeader m_header;
    QByteArray m_data;
    QVector<qint32> m_offsets;
    QVector<quint32> m_lengths;
    QVector<quint32> m_originals;
    QVector<quint32> m_flags;
    QVector<quint32> m_drops;
    QVector<quint64> m_timestamps;
    QVector<QString> m_files;
    BtsnoopStats m_stats;
    QString m_error;
};

struct BtsnoopParseResult {
    /// False when the file header is not btsnoop (error() says why).
    bool ok = false;
    /// True when the progress callback asked the parse to stop.
    bool cancelled = false;
    /// Header failure (ok == false) or record damage (ok == true, log damage).
    QString error;
    BtsnoopLog log;
};

/// Read `data` as a btsnoop log.
///
/// The progress callback runs on the parsing thread every `progressEvery`
/// records and returns false to cancel (a newer load or a shutdown).
BtsnoopParseResult parseBtsnoop(const QByteArray &data,
                                const std::function<bool(int, qint64)> &progress = {},
                                int progressEvery = 2000);

} // namespace egt::hci
