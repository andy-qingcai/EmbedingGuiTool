#include "tools/bus/domain/DecodeConfig.h"

namespace egt::bus {

QString parityTitle(UartParity parity)
{
    switch (parity) {
    case UartParity::None:
        return QStringLiteral("无校验");
    case UartParity::Even:
        return QStringLiteral("偶校验");
    case UartParity::Odd:
        return QStringLiteral("奇校验");
    }
    return QStringLiteral("无校验");
}

QString parityCode(UartParity parity)
{
    switch (parity) {
    case UartParity::None:
        return QStringLiteral("N");
    case UartParity::Even:
        return QStringLiteral("E");
    case UartParity::Odd:
        return QStringLiteral("O");
    }
    return QStringLiteral("N");
}

namespace {

QString missingChannel(const QString &channel)
{
    return QStringLiteral("通道 %1 不在 CSV 表头中").arg(channel);
}

} // namespace

QString validateDecodeConfig(const BusDecodeConfig &config)
{
    switch (config.protocol) {
    case BusProtocol::Uart: {
        if (config.uart.channel.trimmed().isEmpty()) {
            return QStringLiteral("UART 需要选择一个 RX 通道");
        }
        if (config.uart.baud < 1 || config.uart.baud > 100000000) {
            return QStringLiteral("UART 波特率必须在 1..100000000 之间，当前为 %1")
                .arg(config.uart.baud);
        }
        if (config.uart.dataBits < 5 || config.uart.dataBits > 9) {
            return QStringLiteral("UART 数据位必须在 5..9 之间，当前为 %1")
                .arg(config.uart.dataBits);
        }
        if (config.uart.stopBits != 1 && config.uart.stopBits != 2) {
            return QStringLiteral("UART 停止位只能是 1 或 2，当前为 %1")
                .arg(config.uart.stopBits);
        }
        return {};
    }
    case BusProtocol::I2c: {
        if (config.i2c.scl.trimmed().isEmpty() || config.i2c.sda.trimmed().isEmpty()) {
            return QStringLiteral("I2C 需要同时选择 SCL 与 SDA 通道");
        }
        if (config.i2c.scl.compare(config.i2c.sda, Qt::CaseInsensitive) == 0) {
            return QStringLiteral("I2C 的 SCL 与 SDA 不能是同一通道（%1）").arg(config.i2c.scl);
        }
        return {};
    }
    case BusProtocol::Spi: {
        if (config.spi.sclk.trimmed().isEmpty()) {
            return QStringLiteral("SPI 需要选择 SCLK 通道");
        }
        if (config.spi.mosi.trimmed().isEmpty() && config.spi.miso.trimmed().isEmpty()) {
            return QStringLiteral("SPI 至少需要 MOSI 或 MISO 之一");
        }
        if (config.spi.cpol != 0 && config.spi.cpol != 1) {
            return QStringLiteral("SPI CPOL 只能是 0 或 1，当前为 %1").arg(config.spi.cpol);
        }
        if (config.spi.cpha != 0 && config.spi.cpha != 1) {
            return QStringLiteral("SPI CPHA 只能是 0 或 1，当前为 %1").arg(config.spi.cpha);
        }
        if (config.spi.bits < 4 || config.spi.bits > 32) {
            return QStringLiteral("SPI 位宽必须在 4..32 之间，当前为 %1").arg(config.spi.bits);
        }
        const QString clk = config.spi.sclk;
        if (!config.spi.mosi.trimmed().isEmpty()
            && clk.compare(config.spi.mosi, Qt::CaseInsensitive) == 0) {
            return QStringLiteral("SPI 的 SCLK 与 MOSI 不能是同一通道（%1）").arg(clk);
        }
        if (!config.spi.miso.trimmed().isEmpty()
            && clk.compare(config.spi.miso, Qt::CaseInsensitive) == 0) {
            return QStringLiteral("SPI 的 SCLK 与 MISO 不能是同一通道（%1）").arg(clk);
        }
        if (!config.spi.cs.trimmed().isEmpty()
            && clk.compare(config.spi.cs, Qt::CaseInsensitive) == 0) {
            return QStringLiteral("SPI 的 SCLK 与 CS 不能是同一通道（%1）").arg(clk);
        }
        if (!config.spi.mosi.trimmed().isEmpty() && !config.spi.miso.trimmed().isEmpty()
            && config.spi.mosi.compare(config.spi.miso, Qt::CaseInsensitive) == 0) {
            return QStringLiteral("SPI 的 MOSI 与 MISO 不能是同一通道（%1）").arg(config.spi.mosi);
        }
        return {};
    }
    }
    return QStringLiteral("未知协议");
}

QString validateDecodeChannels(const BusDecodeConfig &config, const QStringList &channels,
                               QString *missing)
{
    auto exists = [&channels](const QString &name) {
        for (const QString &channel : channels) {
            if (channel.compare(name, Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
        return false;
    };
    auto fail = [missing](const QString &name) {
        if (missing != nullptr) {
            *missing = name;
        }
        return missingChannel(name);
    };

    switch (config.protocol) {
    case BusProtocol::Uart:
        return exists(config.uart.channel) ? QString() : fail(config.uart.channel);
    case BusProtocol::I2c:
        if (!exists(config.i2c.scl)) {
            return fail(config.i2c.scl);
        }
        return exists(config.i2c.sda) ? QString() : fail(config.i2c.sda);
    case BusProtocol::Spi:
        if (!exists(config.spi.sclk)) {
            return fail(config.spi.sclk);
        }
        if (!config.spi.mosi.trimmed().isEmpty() && !exists(config.spi.mosi)) {
            return fail(config.spi.mosi);
        }
        if (!config.spi.miso.trimmed().isEmpty() && !exists(config.spi.miso)) {
            return fail(config.spi.miso);
        }
        if (!config.spi.cs.trimmed().isEmpty() && !exists(config.spi.cs)) {
            return fail(config.spi.cs);
        }
        return {};
    }
    return QStringLiteral("未知协议");
}

} // namespace egt::bus
