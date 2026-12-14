#pragma once

#include "tools/bus/domain/Capture.h"

#include <functional>

namespace egt::bus {

/// Largest capture file this tool reads (64 MiB; a logic-analyzer export of a
/// few seconds at 16 channels fits comfortably).
inline constexpr qint64 kMaxFileBytes = 64LL << 20;
/// A single line longer than this is refused before it is interpreted.
inline constexpr int kMaxLineLength = 1 << 16;

/// Bounds shared by every importer. A CSV and a VCD are parsed into the same
/// Capture, so they obey the same channel/row/transition/file limits; a parser
/// only reads what it needs and reports the same Chinese sentences.
struct CaptureImportLimits {
    qint64 maxBytes = kMaxFileBytes;
    int maxChannels = kMaxChannels;
    int maxRows = kMaxRows;
    int maxTransitions = kMaxTransitions;
    int maxLineLength = kMaxLineLength;
    /// Called between lines; returning true aborts the parse (shutdown).
    std::function<bool()> cancelled;
};

} // namespace egt::bus
