#include "tools/modbus/domain/crc.h"

namespace egt::modbus {

quint16 crc16(const QByteArray &bytes)
{
    quint16 crc = 0xFFFF;
    for (char raw : bytes) {
        crc ^= static_cast<quint8>(raw);
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x0001) != 0) {
                crc = static_cast<quint16>((crc >> 1) ^ 0xA001);
            } else {
                crc = static_cast<quint16>(crc >> 1);
            }
        }
    }
    return crc;
}

QByteArray appendCrc(const QByteArray &body)
{
    const quint16 crc = crc16(body);
    QByteArray frame = body;
    frame.append(static_cast<char>(crc & 0xFF));
    frame.append(static_cast<char>((crc >> 8) & 0xFF));
    return frame;
}

bool crcValid(const QByteArray &frame)
{
    if (frame.size() < 3) {
        return false;
    }
    const QByteArray body = frame.left(frame.size() - 2);
    const quint16 expected = crc16(body);
    const quint16 actual =
        static_cast<quint16>(static_cast<quint8>(frame.at(frame.size() - 2))
                             | (static_cast<quint8>(frame.at(frame.size() - 1)) << 8));
    return expected == actual;
}

} // namespace egt::modbus
