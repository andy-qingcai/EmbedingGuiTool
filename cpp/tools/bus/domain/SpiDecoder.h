#pragma once

#include "tools/bus/domain/Decoder.h"

namespace egt::bus {

/// SPI decoder (mode 0..3 through CPOL/CPHA).
///
/// Bits are sampled on the clock edge selected by the mode: modes 0 and 3
/// sample the rising edge, modes 1 and 2 the falling edge. With a CS channel
/// each active-low assertion is one transfer and words are framed inside it;
/// without CS the whole capture is one transfer and words are framed every
/// `bits` sample edges. A partial word (CS released mid-word or a capture that
/// ends mid-word) is reported as an error, and the bits are discarded.
DecodeResult decodeSpi(const Capture &capture, const SpiConfig &config,
                       DecodeLimits limits = {});

} // namespace egt::bus
