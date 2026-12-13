#include "tools/imu/domain/Commands.h"

#include "tools/imu/domain/AmspProtocol.h"

namespace egt::imu::domain {

QByteArray buildSetParam(quint16 paramId, qint32 value, quint8 seq)
{
    QByteArray payload;
    payload.reserve(7);
    payload.append(static_cast<char>(paramId & 0xFF));
    payload.append(static_cast<char>((paramId >> 8) & 0xFF));
    payload.append(static_cast<char>(0)); // type: 0 = i32
    payload.append(static_cast<char>(value & 0xFF));
    payload.append(static_cast<char>((value >> 8) & 0xFF));
    payload.append(static_cast<char>((value >> 16) & 0xFF));
    payload.append(static_cast<char>((value >> 24) & 0xFF));
    return encodeFrame(static_cast<quint8>(FrameType::SetParam), seq, payload);
}

QByteArray buildGetParam(quint16 paramId, quint8 seq)
{
    QByteArray payload;
    payload.reserve(2);
    payload.append(static_cast<char>(paramId & 0xFF));
    payload.append(static_cast<char>((paramId >> 8) & 0xFF));
    return encodeFrame(static_cast<quint8>(FrameType::GetParam), seq, payload);
}

QByteArray buildCommand(CommandCode code, quint8 arg, quint8 seq)
{
    QByteArray payload;
    payload.reserve(2);
    payload.append(static_cast<char>(static_cast<quint8>(code)));
    payload.append(static_cast<char>(arg));
    return encodeFrame(static_cast<quint8>(FrameType::Command), seq, payload);
}

QByteArray buildGyroCal(quint8 durationUnits, quint8 seq)
{
    return buildCommand(CommandCode::GyroCal, durationUnits, seq);
}

} // namespace egt::imu::domain
