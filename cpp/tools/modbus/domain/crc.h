#pragma once

#include <QByteArray>

namespace egt::modbus {

/// CRC-16/MODBUS: poly 0xA001 reflected, init 0xFFFF, no final xor.
quint16 crc16(const QByteArray &bytes);

/// Append the CRC little-endian, as RTU frames carry it.
QByteArray appendCrc(const QByteArray &body);

/// True when `frame` is at least three bytes and its trailing CRC matches.
bool crcValid(const QByteArray &frame);

} // namespace egt::modbus
