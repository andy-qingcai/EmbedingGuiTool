#pragma once

#include "tools/bus/domain/Capture.h"
#include "tools/bus/domain/Csv.h"
#include "tools/bus/domain/ImportLimits.h"
#include "tools/bus/domain/Vcd.h"

#include <QByteArray>
#include <QString>

namespace egt::bus {

/// Capture import format chosen in the pane.
enum class CaptureFormat { Auto, Csv, Vcd };

/// "自动识别" / "CSV" / "VCD", for the pane and the snapshot summary.
QString captureFormatTitle(CaptureFormat format);

/// Auto-detection used by CaptureFormat::Auto: the first non-blank line is
/// VCD when it starts with `$` (for example `$timescale`) or mentions
/// `$timescale`; everything else is treated as CSV. Blank lines and a UTF-8
/// BOM are skipped.
CaptureFormat detectCaptureFormat(const QByteArray &data);

/// Parse `data` with the requested importer. Auto runs detectCaptureFormat()
/// first. Both paths produce the same CaptureParseResult shape and obey the
/// same limits; a failed parse leaves `capture` empty.
CaptureParseResult parseCapture(const QByteArray &data, CaptureFormat format,
                                const CaptureImportLimits &limits = {});

} // namespace egt::bus
