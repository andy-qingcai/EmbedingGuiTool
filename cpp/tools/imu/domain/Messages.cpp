#include "tools/imu/domain/Messages.h"

#include "tools/imu/domain/AmspProtocol.h"

#include <cmath>
#include <cstring>

namespace egt::imu::domain {
namespace {

quint8 byteAt(const QByteArray &payload, int offset)
{
    return static_cast<quint8>(payload.at(offset));
}

quint16 u16At(const QByteArray &payload, int offset)
{
    return static_cast<quint16>(byteAt(payload, offset)
                                | (static_cast<quint16>(byteAt(payload, offset + 1)) << 8));
}

qint16 i16At(const QByteArray &payload, int offset)
{
    return static_cast<qint16>(u16At(payload, offset));
}

quint32 u32At(const QByteArray &payload, int offset)
{
    return static_cast<quint32>(byteAt(payload, offset))
        | (static_cast<quint32>(byteAt(payload, offset + 1)) << 8)
        | (static_cast<quint32>(byteAt(payload, offset + 2)) << 16)
        | (static_cast<quint32>(byteAt(payload, offset + 3)) << 24);
}

float f32At(const QByteArray &payload, int offset)
{
    const quint32 bits = u32At(payload, offset);
    float value = 0.0F;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool hasLength(const QByteArray &payload, int expected)
{
    return payload.size() == expected;
}

} // namespace

double ImuSample::accelNormG() const
{
    const double x = accelG(0);
    const double y = accelG(1);
    const double z = accelG(2);
    return std::sqrt(x * x + y * y + z * z);
}

double QuatData::component(int index) const
{
    switch (index) {
    case 0:
        return wRaw / 16384.0;
    case 1:
        return xRaw / 16384.0;
    case 2:
        return yRaw / 16384.0;
    case 3:
        return zRaw / 16384.0;
    default:
        return 0.0;
    }
}

std::optional<ImuSample> decodeImuData(const QByteArray &payload)
{
    if (!hasLength(payload, 22)) {
        return std::nullopt;
    }
    ImuSample sample;
    sample.deviceTimeMs = u32At(payload, 0);
    sample.sampleSeq = u16At(payload, 4);
    sample.gyroRaw[0] = i16At(payload, 6);
    sample.gyroRaw[1] = i16At(payload, 8);
    sample.gyroRaw[2] = i16At(payload, 10);
    sample.accelRaw[0] = i16At(payload, 12);
    sample.accelRaw[1] = i16At(payload, 14);
    sample.accelRaw[2] = i16At(payload, 16);
    sample.buttons = u16At(payload, 18);
    sample.tempRaw = i16At(payload, 20);
    return sample;
}

std::optional<Status> decodeStatus(const QByteArray &payload)
{
    if (!hasLength(payload, 14)) {
        return std::nullopt;
    }
    Status status;
    status.state = byteAt(payload, 0);
    status.errorFlags = byteAt(payload, 1);
    status.fwVersion = u16At(payload, 2);
    status.hwId = u16At(payload, 4);
    status.rateHz = u16At(payload, 6);
    status.tempRaw = i16At(payload, 8);
    status.uptimeMs = u32At(payload, 10);
    return status;
}

std::optional<Ack> decodeAck(const QByteArray &payload)
{
    if (!hasLength(payload, 4)) {
        return std::nullopt;
    }
    Ack ack;
    ack.cmdType = byteAt(payload, 0);
    ack.result = byteAt(payload, 1);
    ack.cmdSeq = u16At(payload, 2);
    return ack;
}

std::optional<CalResult> decodeCalResult(const QByteArray &payload)
{
    if (!hasLength(payload, 18)) {
        return std::nullopt;
    }
    CalResult result;
    result.calType = byteAt(payload, 0);
    result.status = byteAt(payload, 1);
    for (int axis = 0; axis < 3; ++axis) {
        result.values[axis] = f32At(payload, 2 + axis * 4);
    }
    result.quality = f32At(payload, 14);
    return result;
}

std::optional<ParamValue> decodeParamValue(const QByteArray &payload)
{
    if (!hasLength(payload, 7)) {
        return std::nullopt;
    }
    ParamValue value;
    value.paramId = u16At(payload, 0);
    value.type = byteAt(payload, 2);
    if (value.type == 1) {
        value.floatValue = f32At(payload, 3);
        value.intValue = static_cast<qint32>(u32At(payload, 3));
    } else {
        value.intValue = static_cast<qint32>(u32At(payload, 3));
        std::memcpy(&value.floatValue, &value.intValue, sizeof(value.floatValue));
    }
    return value;
}

std::optional<QuatData> decodeQuatData(const QByteArray &payload)
{
    if (!hasLength(payload, 16)) {
        return std::nullopt;
    }
    QuatData quat;
    quat.timeMs = u32At(payload, 0);
    quat.seq = u16At(payload, 4);
    quat.wRaw = i16At(payload, 6);
    quat.xRaw = i16At(payload, 8);
    quat.yRaw = i16At(payload, 10);
    quat.zRaw = i16At(payload, 12);
    quat.flags = u16At(payload, 14);
    return quat;
}

QString frameTypeName(quint8 type)
{
    switch (static_cast<FrameType>(type)) {
    case FrameType::ImuData:
        return QStringLiteral("IMU_DATA");
    case FrameType::Status:
        return QStringLiteral("STATUS");
    case FrameType::Ack:
        return QStringLiteral("ACK");
    case FrameType::CalResult:
        return QStringLiteral("CAL_RESULT");
    case FrameType::ParamValue:
        return QStringLiteral("PARAM_VALUE");
    case FrameType::QuatData:
        return QStringLiteral("QUAT_DATA");
    case FrameType::SetParam:
        return QStringLiteral("SET_PARAM");
    case FrameType::GetParam:
        return QStringLiteral("GET_PARAM");
    case FrameType::Command:
        return QStringLiteral("CMD");
    }
    return QStringLiteral("0x%1").arg(type, 2, 16, QLatin1Char('0'));
}

} // namespace egt::imu::domain
