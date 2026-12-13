#pragma once

#include "tools/bus/domain/Decoder.h"

namespace egt::bus {

/// I2C decoder for 7-bit addressing.
///
/// START/STOP are SDA changes while SCL is high; a START inside an open
/// transfer is a repeated START. Bits are sampled on actual SCL rising edges
/// (clock stretching therefore needs no special case). Each byte has an ACK
/// slot: ACK/NACK is part of the address/data summary, and `error` is reserved
/// for protocol violations (an SDA stop outside a transfer, or a transfer that
/// the capture ends before STOP). A transfer summary is emitted at STOP, at a
/// repeated START and at the end of the capture.
DecodeResult decodeI2c(const Capture &capture, const I2cConfig &config,
                       DecodeLimits limits = {});

} // namespace egt::bus
