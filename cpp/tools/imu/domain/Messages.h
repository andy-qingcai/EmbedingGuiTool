#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include <optional>

namespace egt::imu::domain {

/// Decoded 0x01 IMU_DATA payload (22 bytes).
///
/// Raw values are kept so the history can stay compact; the accessors apply the
/// documented scale factors (gyro 0.01 dps/LSB, accel 1 mg/LSB, temp 0.01 C/LSB).
struct ImuSample {
    quint32 deviceTimeMs = 0;
    quint16 sampleSeq = 0;
    qint16 gyroRaw[3] = {0, 0, 0};
    qint16 accelRaw[3] = {0, 0, 0};
    quint16 buttons = 0;
    qint16 tempRaw = 0;

    double gyroDps(int axis) const { return gyroRaw[axis] * 0.01; }
    double accelG(int axis) const { return accelRaw[axis] * 0.001; }
    double tempC() const { return tempRaw * 0.01; }
    double accelNormG() const;
};

/// Decoded 0x02 STATUS payload (14 bytes).
struct Status {
    quint8 state = 0;
    quint8 errorFlags = 0;
    quint16 fwVersion = 0;
    quint16 hwId = 0;
    quint16 rateHz = 0;
    qint16 tempRaw = 0;
    quint32 uptimeMs = 0;

    quint8 fwMajor() const { return static_cast<quint8>(fwVersion >> 8); }
    quint8 fwMinor() const { return static_cast<quint8>(fwVersion & 0xFF); }
    double tempC() const { return tempRaw * 0.01; }
};

/// Decoded 0x03 ACK payload (4 bytes).
struct Ack {
    quint8 cmdType = 0;
    quint8 result = 0;
    quint16 cmdSeq = 0;
};

/// Decoded 0x04 CAL_RESULT payload (18 bytes).
struct CalResult {
    quint8 calType = 0;
    quint8 status = 0;
    float values[3] = {0.0F, 0.0F, 0.0F};
    float quality = 0.0F;
};

/// Decoded 0x05 PARAM_VALUE payload (7 bytes).
struct ParamValue {
    quint16 paramId = 0;
    quint8 type = 0; // 0 = i32, 1 = f32
    qint32 intValue = 0;
    float floatValue = 0.0F;
};

/// Decoded 0x06 QUAT_DATA payload (16 bytes, reserved).
struct QuatData {
    quint32 timeMs = 0;
    quint16 seq = 0;
    qint16 wRaw = 0;
    qint16 xRaw = 0;
    qint16 yRaw = 0;
    qint16 zRaw = 0;
    quint16 flags = 0;

    /// Raw components are Q14 fixed point (2^-14 per LSB, range +-1.99997).
    double component(int index) const;
};

std::optional<ImuSample> decodeImuData(const QByteArray &payload);
std::optional<Status> decodeStatus(const QByteArray &payload);
std::optional<Ack> decodeAck(const QByteArray &payload);
std::optional<CalResult> decodeCalResult(const QByteArray &payload);
std::optional<ParamValue> decodeParamValue(const QByteArray &payload);
std::optional<QuatData> decodeQuatData(const QByteArray &payload);

/// Human-readable (English) name for a frame type; presentation decides how to
/// phrase it for the user.
QString frameTypeName(quint8 type);

} // namespace egt::imu::domain
