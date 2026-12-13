#pragma once

#include "tools/tsprof/domain/models.h"

namespace egt::tsprof {

/// Pair BEGIN/END records per channel using LIFO nesting and flag spans that
/// overlap a DROP gap.
///
/// Unmatched END records, BEGIN records still open at end of stream, and spans
/// whose duration includes a gap are reported as anomalies; nothing is dropped
/// silently. Pairing anomalies are capped at `maxAnomalies`, and the excess is
/// counted in `suppressed`.
struct SpanBuild {
    QVector<Span> spans;
    QVector<Anomaly> anomalies;
    quint64 suppressed = 0;
    quint64 corruptedSpans = 0;
};

SpanBuild buildSpans(const Trace &trace, int maxAnomalies = 10'000);

/// Full analysis: move the trace in, pair spans, compute per-channel summary
/// and span-duration statistics.
///
/// Only spans that do not overlap a gap contribute to the duration statistics;
/// a gap-inflated duration would describe the overflow, not the measured work.
Analysis analyze(Trace trace, int maxAnomalies = 10'000);

} // namespace egt::tsprof
