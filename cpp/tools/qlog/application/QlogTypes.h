#pragma once

#include "tools/qlog/domain/QlogProtocol.h"

#include <QSet>
#include <QString>
#include <QVector>

#include <memory>
#include <optional>

namespace egt::qlog {

/// Rows the display receives per snapshot; more matches are counted, not sent.
inline constexpr int kMaxRows = 5000;
/// Records the worker keeps for filtering; beyond this only the counters grow.
inline constexpr int kMaxRecords = 100000;
/// Longest search text a filter may carry.
inline constexpr int kMaxFilterText = 200;
/// Largest stream / ELF file the tool reads.
inline constexpr qint64 kMaxStreamBytes = 64LL << 20;
inline constexpr qint64 kMaxElfBytes = 256LL << 20;
inline constexpr qint64 kMaxDictionaryJsonBytes = 64LL << 20;

enum class QlogState { Idle, Loading, Ready, Error };

struct QlogRow {
    /// 0-based ordinal among all decoded frames of the current stream.
    int index = 0;
    Severity severity = Severity::Info;
    std::optional<quint64> timestamp;
    quint32 stringId = 0;
    /// True when the dictionary knew the ID (whether or not ARGS matched).
    bool knownString = true;
    QString message;
};

inline bool operator==(const QlogRow &left, const QlogRow &right)
{
    return left.index == right.index && left.severity == right.severity
        && left.timestamp == right.timestamp && left.stringId == right.stringId
        && left.knownString == right.knownString && left.message == right.message;
}

inline bool operator!=(const QlogRow &left, const QlogRow &right)
{
    return !(left == right);
}

/// Severity set (empty = all) plus a case-insensitive substring of the
/// rendered message. Both restrict; an empty filter matches everything.
struct QlogFilter {
    QSet<int> severities;
    QString text;

    bool isEmpty() const { return severities.isEmpty() && text.isEmpty(); }
};

inline bool operator==(const QlogFilter &left, const QlogFilter &right)
{
    return left.severities == right.severities && left.text == right.text;
}

inline bool operator!=(const QlogFilter &left, const QlogFilter &right)
{
    return !(left == right);
}

/// Trim and validate a filter. Returns false and fills `error` for an unknown
/// severity or a text that is too long; the caller keeps the previous filter.
bool validateQlogFilter(const QlogFilter &filter, QString *error);
QlogFilter trimmedQlogFilter(const QlogFilter &filter);

struct QlogStats {
    quint64 framesOk = 0;
    quint64 crcErrors = 0;
    quint64 resyncs = 0;
    quint64 bytesDropped = 0;
    quint64 truncatedTail = 0;
    quint64 unknownIds = 0;
    /// Frames whose ARGS did not match the dictionary format text.
    quint64 argMismatches = 0;
    /// Bytes of the stream that were handed to the parser.
    quint64 bytesRead = 0;
    /// Frames decoded in total (also those beyond kMaxRecords).
    int recordsTotal = 0;
    /// Records kept for filtering / display.
    int recordsKept = 0;
    int dictionaryCount = 0;
    int dictionarySymbols = 0;
    int dictionaryBlind = 0;
    QString dictionarySource;
    QString elfType;
};

struct QlogSnapshot {
    quint64 revision = 0;
    QlogState state = QlogState::Idle;
    QString elfPath;
    QString dictionaryJsonPath;
    QString streamPath;
    QString error;
    QString notice;
    ProtocolConfig config;
    qint64 fileSize = 0;
    quint64 progressBytes = 0;
    int progressRecords = 0;
    QlogStats stats;
    QlogFilter filter;
    /// Rows matching the filter (all of them, not only the rows sent).
    int matches = 0;
    /// First rows of the current filter, at most kMaxRows.
    QVector<QlogRow> rows;
    /// More rows match than `rows` holds.
    bool rowsTruncated = false;
    /// More frames were decoded than were kept (kMaxRecords).
    bool recordsTruncated = false;
    bool loading = false;
};

using QlogSnapshotPtr = std::shared_ptr<const QlogSnapshot>;

} // namespace egt::qlog
