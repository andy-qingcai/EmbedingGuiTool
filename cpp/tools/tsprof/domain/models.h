#pragma once

#include "tools/tsprof/domain/protocol.h"

#include <QMap>
#include <QString>
#include <QVector>

#include <optional>

namespace egt::tsprof {

/// One channel descriptor from the session header.
struct Channel {
    quint8 id = 0;
    quint8 kind = 0;
    QString name;
};

/// A data record that carries a point in time (INSTANT / BEGIN / END).
struct Event {
    /// Index among data events, in stream order (DROP records are not events).
    quint64 index = 0;
    RecordType type = RecordType::Instant;
    quint8 channel = 0;
    /// Reconstructed absolute time in ticks, relative to start_tick.
    quint64 t = 0;
};

/// A DROP / DROPCNT pair: the gap window and how many events were lost in it.
struct Gap {
    /// Time of the last successfully written record before the overflow.
    quint64 start = 0;
    /// Time of the DROP recovery record.
    quint64 end = 0;
    /// Event count reported by the matching DROPCNT (0 until it arrives).
    quint64 dropped = 0;
};

/// One SEQ frame: the MCU's cumulative count of written data records.
struct SeqMark {
    quint64 t = 0;
    /// Data records this decoder has accounted for (survivors + DROPs + lost).
    quint64 accounted = 0;
    /// The SEQ payload (what the MCU says it wrote).
    quint64 written = 0;
};

enum class AnomalyKind {
    EndWithoutBegin,
    UnclosedBegin,
    ReservedType,
    CorruptedSpan,
    DropCountWithoutGap,
    SeqGap,
    SpanCrossesGap,
    RecordLimit,
    TruncatedTail,
    DecodeCancelled,
};

/// Stable English key for exports ("end_without_begin", ...).
QString anomalyKindKey(AnomalyKind kind);

/// User-visible Chinese label for tables.
QString anomalyKindLabel(AnomalyKind kind);

/// A defect the decoder or the span analyzer reports instead of hiding.
struct Anomaly {
    AnomalyKind kind = AnomalyKind::CorruptedSpan;
    quint8 channel = 0;
    /// Best-known time (ticks); 0 before the first tick-carrying record.
    quint64 t = 0;
    /// Chinese explanation with the concrete offsets/counts.
    QString detail;
};

/// The decoded session: header, events, gaps and decoder diagnostics.
///
/// The timeline `t` is 64-bit and never wraps. Tick payloads are u32 absolute
/// counter readings; the decoder accumulates `(payload - prev) mod 2^32`, so a
/// counter wrap yields the correct delta as long as consecutive tick-carrying
/// records are closer than 2^31 ticks.
struct Trace {
    quint32 tickHz = 0;
    quint8 flags = 0;
    quint32 startTick = 0;
    QMap<quint8, Channel> channels;
    /// Channel ids in session-header order (the summary and exports use it).
    QVector<quint8> channelOrder;
    QVector<Event> events;
    QVector<Gap> gaps;
    QVector<SeqMark> seqMarks;
    QVector<Anomaly> anomalies;

    /// Number of DROP frames seen (they are data records for SEQ accounting).
    quint64 dropRecords = 0;
    /// Sum of every DROPCNT payload.
    quint64 droppedTotal = 0;
    /// Records quantified as lost in transit (SEQ deltas plus rollbacks).
    quint64 lostInTransit = 0;
    /// Records discarded by a resync rollback (included in lostInTransit).
    quint64 rolledBackRecords = 0;
    /// Valid frames processed (bounded by DecodeLimits::maxRecords).
    quint64 framesRead = 0;
    /// Time of the last tick-carrying record (event or DROP).
    quint64 lastTick = 0;
    /// Anomalies dropped after the per-decode cap; reported as a count.
    quint64 suppressedAnomalies = 0;
    /// Number of successful sliding resynchronizations.
    quint64 resyncs = 0;
    /// Bytes discarded by the resynchronizer.
    quint64 corruptedBytes = 0;

    /// Decoding stopped before the end of the input (tail, damage, limit).
    bool truncated = false;
    /// Stopped because DecodeLimits::maxRecords was reached.
    bool recordLimitReached = false;
    /// Why decoding stopped early; empty for a clean stream.
    QString decodeError;

    bool hasChannel(quint8 id) const { return channels.contains(id); }
    /// Declared name, or "chan<id>" for an undeclared channel.
    QString channelName(quint8 id) const;
    /// Declared kind bits, or 0 for an undeclared channel.
    quint8 channelKind(quint8 id) const;
};

/// Descriptive statistics of one duration sample set. `count == 0` means no
/// valid sample; every numeric field is then zero and `empty()` is true.
struct Stats {
    quint64 count = 0;
    quint64 total = 0;
    quint64 min = 0;
    quint64 max = 0;
    double mean = 0.0;
    double stddev = 0.0;
    double p50 = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;

    bool empty() const { return count == 0; }
};

/// A paired BEGIN/END interval on one channel. `corrupted` means the interval
/// overlaps a DROP gap, so its duration includes lost time and is excluded
/// from statistics.
struct Span {
    quint8 channel = 0;
    quint64 begin = 0;
    quint64 end = 0;
    bool corrupted = false;

    quint64 duration() const { return end >= begin ? end - begin : 0; }
};

/// Per-channel totals for the summary table.
struct ChannelStat {
    quint8 id = 0;
    QString name;
    quint8 kind = 0;
    bool declared = false;
    quint64 instant = 0;
    quint64 begin = 0;
    quint64 end = 0;
    quint64 spans = 0;
    quint64 corruptedSpans = 0;
    quint64 anomalies = 0;

    quint64 events() const { return instant + begin + end; }
};

/// Durations of one channel's valid spans.
struct SpanStat {
    quint8 channel = 0;
    QString name;
    Stats stats;
    /// Spans excluded because they overlap a gap.
    quint64 corrupted = 0;
};

/// Everything the display and the exports need about one decoded session.
struct Analysis {
    Trace trace;
    QVector<Span> spans;
    QVector<ChannelStat> channels;
    QVector<SpanStat> spanStats;
    /// Decoder anomalies followed by span-pairing anomalies.
    QVector<Anomaly> anomalies;
    quint64 corruptedSpans = 0;
    /// Anomalies beyond the cap (decoder plus span pairing); shown as a count.
    quint64 suppressedAnomalies = 0;

    quint64 durationTicks() const { return trace.lastTick; }
};

} // namespace egt::tsprof
