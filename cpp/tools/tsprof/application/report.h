#pragma once

#include "tools/tsprof/domain/models.h"

#include <QJsonDocument>
#include <QString>

namespace egt::tsprof {

/// Header of the span CSV export, without a byte-order mark.
QString spansCsvHeader();

/// One CSV line for a span (channel, name, tick window, duration, status).
QString spanCsvRow(const Analysis &analysis, const Span &span);

/// Complete JSON report: session header, counts, channels, statistics, gaps,
/// anomalies and a bounded span list. `maxSpans` keeps a large session from
/// producing an unbounded document; `spans_truncated` says when it applied.
QJsonDocument analysisToJson(const Analysis &analysis, const QString &sourcePath = {},
                             int maxSpans = 50'000);

} // namespace egt::tsprof
