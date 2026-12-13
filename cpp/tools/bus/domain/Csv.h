#pragma once

#include "tools/bus/domain/Capture.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <functional>

namespace egt::bus {

/// Largest CSV this tool reads (64 MiB; a logic-analyzer export of a few
/// seconds at 16 channels fits comfortably).
inline constexpr qint64 kMaxFileBytes = 64LL << 20;
/// A single CSV line longer than this is refused before it is split.
inline constexpr int kMaxLineLength = 1 << 16;

struct CsvLimits {
    qint64 maxBytes = kMaxFileBytes;
    int maxChannels = kMaxChannels;
    int maxRows = kMaxRows;
    int maxTransitions = kMaxTransitions;
    int maxLineLength = kMaxLineLength;
    /// Called between lines; returning true aborts the parse (shutdown).
    std::function<bool()> cancelled;
};

struct CsvParseResult {
    bool ok = false;
    /// Fatal reason (Chinese, includes the line number when there is one).
    QString error;
    /// Empty when `ok` is false.
    Capture capture;
    QStringList warnings;
    bool cancelled = false;
};

/// Parse a logic-analyzer CSV snapshot log.
///
/// Accepted shape: a header line whose first cell is a time column (`Time`,
/// `time`, `Time [s]`, `t`, `timestamp`, `x`, …) followed by one cell per
/// channel (`CH0`, `D3`, `Channel 0`, arbitrary names are fine). Data cells
/// are decimal seconds and 0/1 levels (0.0/1.0 accepted). Blank lines and lines
/// starting with `#`, `;` or `//` are skipped; a UTF-8 BOM and CRLF endings are
/// tolerated; one trailing empty cell on a line is ignored.
///
/// Refused with an explicit sentence: malformed/duplicate headers, unknown
/// level values, non-monotonic timestamps, a wrong cell count, more channels /
/// rows / transitions than the limits allow, oversized input and overlong
/// lines. The parser reads no file and has no QtWidgets dependency.
CsvParseResult parseCaptureCsv(const QByteArray &data, const CsvLimits &limits = {});

} // namespace egt::bus
