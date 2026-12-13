#include "tools/bus/domain/Decoder.h"

#include "tools/bus/domain/I2cDecoder.h"
#include "tools/bus/domain/SpiDecoder.h"
#include "tools/bus/domain/UartDecoder.h"

namespace egt::bus {

DecodeResult runDecode(const Capture &capture, const BusDecodeConfig &config, DecodeLimits limits)
{
    const QString structural = validateDecodeConfig(config);
    if (!structural.isEmpty()) {
        DecodeResult result;
        result.error = structural;
        return result;
    }
    const QString missing = validateDecodeChannels(config, capture.channelNames());
    if (!missing.isEmpty()) {
        DecodeResult result;
        result.error = missing;
        return result;
    }

    switch (config.protocol) {
    case BusProtocol::Uart:
        return decodeUart(capture, config.uart, limits);
    case BusProtocol::I2c:
        return decodeI2c(capture, config.i2c, limits);
    case BusProtocol::Spi:
        return decodeSpi(capture, config.spi, limits);
    }
    DecodeResult result;
    result.error = QStringLiteral("未知协议");
    return result;
}

} // namespace egt::bus
