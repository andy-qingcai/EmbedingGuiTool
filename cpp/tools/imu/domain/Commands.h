#pragma once

#include <QByteArray>
#include <QtGlobal>

namespace egt::imu::domain {

/// Host -> device command codes carried by 0x83 CMD.
enum class CommandCode : quint8 {
    StartStream = 0,
    StopStream = 1,
    SaveParams = 2,
    GyroCal = 3,
    AccelCal = 4,
    SoftReset = 5,
    ClearErrors = 6,
    Recenter = 7,
};

/// Device parameter ids from the protocol's parameter table.
enum class ParamId : quint16 {
    RateHz = 1000,
    GyroRangeDps = 1001,
    AccelRangeG = 1002,
    StreamRaw = 1003,
};

/// Builds 0x81 SET_PARAM with an i32 value.
QByteArray buildSetParam(quint16 paramId, qint32 value, quint8 seq);

/// Builds 0x82 GET_PARAM.
QByteArray buildGetParam(quint16 paramId, quint8 seq);

/// Builds 0x83 CMD. `arg` is the GYRO_CAL duration in units of 100 ms; the
/// other commands ignore it and the specification reserves it as 0.
QByteArray buildCommand(CommandCode code, quint8 arg, quint8 seq);

/// Convenience for the default GYRO_CAL duration (0 = device default, 1 s).
QByteArray buildGyroCal(quint8 durationUnits, quint8 seq);

} // namespace egt::imu::domain
