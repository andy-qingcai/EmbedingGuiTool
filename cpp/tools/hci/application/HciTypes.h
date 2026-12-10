#pragma once

#include "tools/hci/domain/Btsnoop.h"

#include <QSet>
#include <QString>
#include <QVector>

#include <memory>
#include <optional>

namespace egt::hci {

/// Rows the display gets per snapshot; more matches are counted, not sent.
inline constexpr int kMaxRows = 5000;
/// Longest search text a filter may carry.
inline constexpr int kMaxFilterText = 200;
/// Largest log the tool reads (64 MiB; a bug-report log is a few MB at most).
inline constexpr qint64 kDefaultMaxFileBytes = 64LL << 20;
/// Folder imports may contain many files; this bounds their combined bytes.
inline constexpr qint64 kDefaultMaxFolderBytes = 512LL << 20;
/// A detail view shows at most this many payload bytes; a corrupt record can be 1 MiB.
inline constexpr int kDetailHexBytes = 1 << 16;

enum class HciSearchMode { Substring, Regex, Hex, Address };

/// Which records the user wants to see. An empty member means "no
/// restriction"; members are OR-ed inside one set and AND-ed between them.
/// `text` is matched according to `searchMode`: case-insensitive summary /
/// address / opcode substring, a regular expression, raw packet hex, or a
/// Bluetooth address substring.
struct HciFilter {
    QSet<QString> kinds;
    QSet<QString> directions;
    QString text;
    HciSearchMode searchMode = HciSearchMode::Substring;

    bool isEmpty() const { return kinds.isEmpty() && directions.isEmpty() && text.isEmpty(); }
};

inline bool operator==(const HciFilter &left, const HciFilter &right)
{
    return left.kinds == right.kinds && left.directions == right.directions
        && left.text == right.text && left.searchMode == right.searchMode;
}

inline bool operator!=(const HciFilter &left, const HciFilter &right)
{
    return !(left == right);
}

/// Trim and check a filter. Returns false and fills `error` with a sentence
/// for an unknown kind/direction or a text that is too long; the caller keeps
/// the previous filter then.
bool validateHciFilter(const HciFilter &filter, QString *error);
/// The same filter with its text trimmed.
HciFilter trimmedHciFilter(const HciFilter &filter);

enum class HciState { Idle, Loading, Ready, Error };

struct HciRow {
    /// Index into the parsed log (0-based), stable for the current log.
    int index = 0;
    /// Microseconds since year 0, as the file stores it.
    quint64 timestampUs = 0;
    qint64 unixTimestampUs = 0;
    /// "sent" or "received".
    QString direction;
    /// "command", "event", "acl", "sco", "iso" or "unknown".
    QString kind;
    int length = 0;
    QString summary;
    /// Source file for a folder import (empty for a single-file load).
    QString file;
};

inline bool operator==(const HciRow &left, const HciRow &right)
{
    return left.index == right.index && left.timestampUs == right.timestampUs
        && left.unixTimestampUs == right.unixTimestampUs && left.direction == right.direction
        && left.kind == right.kind && left.length == right.length
        && left.summary == right.summary && left.file == right.file;
}

inline bool operator!=(const HciRow &left, const HciRow &right)
{
    return !(left == right);
}

struct HciDetail {
    HciRow row;
    QVector<QPair<QString, QString>> fields;
    QString hex;
    /// Raw H4 payload, used by the packet-segment breakdown.
    QByteArray payload;
};

struct HciSnapshot {
    quint64 revision = 0;
    HciState state = HciState::Idle;
    QString path;
    qint64 fileSize = 0;
    std::optional<BtsnoopHeader> header;
    int total = 0;
    int commands = 0;
    int events = 0;
    int acl = 0;
    int sco = 0;
    int iso = 0;
    int unknown = 0;
    quint32 drops = 0;
    std::optional<qint64> firstTimestampUs;
    std::optional<qint64> lastTimestampUs;
    /// Last failure (empty when there is none). Kept while a truncated log
    /// still has rows to show.
    QString error;
    /// The parse stopped before the end of the file (error says why).
    bool truncated = false;
    HciFilter filter;
    /// Records matching the filter (all of them, not only the rows sent).
    int matches = 0;
    /// The first rows of the current filter, at most kMaxRows.
    QVector<HciRow> rows;
    /// More records match than rows holds.
    bool rowsTruncated = false;
    /// The worker is filtering: rows still belongs to the previous filter.
    bool querying = false;
    int progressRecords = 0;
    qint64 progressBytes = 0;
    bool loading = false;
};

using HciSnapshotPtr = std::shared_ptr<const HciSnapshot>;

struct HciRecordResult {
    enum class Status { Found, Missing, Invalid };
    Status status = Status::Missing;
    HciDetail detail;
    QString error;
};

} // namespace egt::hci
