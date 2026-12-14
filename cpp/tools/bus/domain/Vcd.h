#pragma once

#include "tools/bus/domain/Capture.h"
#include "tools/bus/domain/ImportLimits.h"

#include <QByteArray>

namespace egt::bus {

using VcdLimits = CaptureImportLimits;
using VcdParseResult = CaptureParseResult;

/// Parse a Value Change Dump (VCD) digital waveform into a Capture.
///
/// Supported subset, chosen for logic-analyzer exports rather than full
/// simulator dumps:
/// * `$timescale` with `s`, `ms`, `us` (also `µs`/`μs`), `ns`, `ps`, `fs`;
///   a missing timescale falls back to 1 ns with a warning.
/// * `$scope` / `$upscope` (used only to disambiguate duplicate names),
///   `$var` with a 1-bit scalar (any declared type; vectors are refused with a
///   line-aware sentence), `$enddefinitions`.
/// * `#<ticks>` timestamps (must not go backwards).
/// * `0<id>` / `1<id>` scalar changes and `$dumpvars` / `$dumpall` snapshots.
///
/// Refused with an explicit sentence: vectors (`b…` changes or a width other
/// than 1), unknown levels (`x`/`z`/…), `$dumpoff`/`$dumpon`, undeclared
/// identifiers, unknown `$` commands, bad timescales/timestamps, duplicate
/// identifiers or channel names, and every file/channel/row/transition bound.
/// `$date`, `$version` and `$comment` are skipped. The parser reads no file
/// and has no QtWidgets dependency.
VcdParseResult parseCaptureVcd(const QByteArray &data, const VcdLimits &limits = {});

} // namespace egt::bus
