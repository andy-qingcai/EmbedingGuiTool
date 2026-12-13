#pragma once

#include "tools/bus/domain/Event.h"

#include <QString>

namespace egt::bus {

enum class UartParity { None, Even, Odd };
enum class SpiBitOrder { MsbFirst, LsbFirst };

struct UartConfig {
    QString channel;
    int baud = 115200;
    int dataBits = 8;
    UartParity parity = UartParity::None;
    int stopBits = 1;
};

struct I2cConfig {
    QString scl;
    QString sda;
};

/// SPI mode is carried as its two bits so decoders and tests never have to
/// remap a mode integer: mode 0 = CPOL 0 / CPHA 0, mode 3 = 1 / 1.
struct SpiConfig {
    QString sclk;
    QString mosi;
    QString miso;
    /// Empty means no chip-select line: words are framed by `bits` instead.
    QString cs;
    int cpol = 0;
    int cpha = 0;
    int bits = 8;
    SpiBitOrder bitOrder = SpiBitOrder::MsbFirst;
};

struct BusDecodeConfig {
    BusProtocol protocol = BusProtocol::Uart;
    UartConfig uart;
    I2cConfig i2c;
    SpiConfig spi;
};

inline bool operator==(const BusDecodeConfig &left, const BusDecodeConfig &right)
{
    return left.protocol == right.protocol && left.uart.channel == right.uart.channel
        && left.uart.baud == right.uart.baud && left.uart.dataBits == right.uart.dataBits
        && left.uart.parity == right.uart.parity && left.uart.stopBits == right.uart.stopBits
        && left.i2c.scl == right.i2c.scl && left.i2c.sda == right.i2c.sda
        && left.spi.sclk == right.spi.sclk && left.spi.mosi == right.spi.mosi
        && left.spi.miso == right.spi.miso && left.spi.cs == right.spi.cs
        && left.spi.cpol == right.spi.cpol && left.spi.cpha == right.spi.cpha
        && left.spi.bits == right.spi.bits && left.spi.bitOrder == right.spi.bitOrder;
}

inline bool operator!=(const BusDecodeConfig &left, const BusDecodeConfig &right)
{
    return !(left == right);
}

/// Structural validation (ranges, required roles, distinct channels). Returns
/// an empty string when the configuration is usable; existence in a particular
/// capture is checked separately by validateDecodeChannels().
QString validateDecodeConfig(const BusDecodeConfig &config);

/// Checks that every configured channel name exists in `channels`. `missing`
/// receives the first missing name for callers that want to point at it.
QString validateDecodeChannels(const BusDecodeConfig &config, const QStringList &channels,
                               QString *missing = nullptr);

/// Human wording of a parity setting ("无校验", "偶校验", "奇校验").
QString parityTitle(UartParity parity);
/// Single-letter parity code used in decoder details ("N"/"E"/"O").
QString parityCode(UartParity parity);

} // namespace egt::bus
