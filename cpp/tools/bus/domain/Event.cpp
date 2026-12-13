#include "tools/bus/domain/Event.h"

namespace egt::bus {

QString protocolKey(BusProtocol protocol)
{
    switch (protocol) {
    case BusProtocol::Uart:
        return QStringLiteral("uart");
    case BusProtocol::I2c:
        return QStringLiteral("i2c");
    case BusProtocol::Spi:
        return QStringLiteral("spi");
    }
    return QStringLiteral("uart");
}

QString protocolTitle(BusProtocol protocol)
{
    switch (protocol) {
    case BusProtocol::Uart:
        return QStringLiteral("UART");
    case BusProtocol::I2c:
        return QStringLiteral("I2C");
    case BusProtocol::Spi:
        return QStringLiteral("SPI");
    }
    return QStringLiteral("UART");
}

} // namespace egt::bus
