#pragma once

#include "tools/bus/domain/Decoder.h"

namespace egt::bus {

/// Asynchronous UART decoder (LSB-first).
///
/// The line idles high. Every falling edge is a start candidate; the bit is
/// verified at its centre, then data, parity and stop bits are sampled at
/// their centres. A frame whose stop sample is low is a framing error and a
/// parity mismatch is a parity error; both still produce a byte event with
/// `error = true`. Candidates inside a decoded frame are skipped, so data
/// edges cannot be mistaken for start bits. A frame whose last sample would
/// fall beyond the capture end is reported as truncated.
DecodeResult decodeUart(const Capture &capture, const UartConfig &config,
                        DecodeLimits limits = {});

} // namespace egt::bus
