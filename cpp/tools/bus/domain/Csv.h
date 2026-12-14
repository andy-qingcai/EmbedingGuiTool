#pragma once

#include "tools/bus/domain/Capture.h"
#include "tools/bus/domain/ImportLimits.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace egt::bus {

using CsvLimits = CaptureImportLimits;
using CsvParseResult = CaptureParseResult;

/// Parse a logic-analyzer CSV snapshot log.
///
/// Accepted shape: a header line whose first cell is a time column (`Time`,
/// `time`, `Time [s]`, `t`, `timestamp`, `x`, …) followed by one cell per
/// channel (`CH0`, `D3`, `Channel 0`, arbitrary names are fine). Data cells
/// are decimal seconds and 0/1 levels (0.0/1.0 accepted). Blank lines and lines
/// starting with `#`, `;` or `//` are skipped; a UTF-8 BOM and CRLF endings are
/// tolerated; quoted cells and one trailing empty cell on a line are accepted.
/// This also covers Saleae Logic 2 digital exports
/// (`Time [s], Channel 0, Channel 1, …`), including quoted headers.
///
/// Refused with an explicit sentence: malformed/duplicate headers, unknown
/// level values (an analog column with values such as 0.5 is called out as
/// analog instead of silently rounding), non-monotonic timestamps, a wrong
/// cell count, more channels / rows / transitions than the limits allow,
/// oversized input and overlong lines. The parser reads no file and has no
/// QtWidgets dependency.
CsvParseResult parseCaptureCsv(const QByteArray &data, const CsvLimits &limits = {});

} // namespace egt::bus
