#pragma once

#include "tools/ppk2/domain/model.h"

#include <QByteArray>
#include <QVector>

namespace egt::ppk2::domain {

/// Official PPKCommands (pc-nrfconnect-ppk src/constants.ts).
enum class Cmd : quint8 {
    GetMetadata = 0x19,
    AverageStart = 0x06,
    AverageStop = 0x07,
    SetPowerMode = 0x11,
    DeviceRunningSet = 0x0C,
    RegulatorSet = 0x0D,
    ResUserSet = 0x12,
    SpikeFilteringOn = 0x15,
    SpikeFilteringOff = 0x16,
    Reset = 0x20, ///< USB re-enumeration; never sent by the tool's normal flow
};

QByteArray cmdGetMetadata();
QByteArray cmdStart();
QByteArray cmdStop();
QByteArray cmdSetMode(MeasurementMode mode);
QByteArray cmdSetSourceVoltage(const SourceVoltage &voltage);
QByteArray cmdSetDutPower(bool on);
/// 0x12 with a range 0-4; an out-of-range value is a programming error.
QByteArray cmdSetResistorRange(int range);
QByteArray cmdSpikeFiltering(bool on);

struct MetadataParseResult {
    DeviceIdentity identity;
    CalibrationTable calibration;
};

/// Parse the ASCII metadata reply ("Key: value" lines ending with END).
/// Tolerant: unknown keys ignored; missing/malformed numbers fall back to defaults.
MetadataParseResult parseMetadata(const QString &text);

/// Stream bytes -> sample words (accumulates a remainder shorter than one word).
class SampleStreamParser {
public:
    QVector<SampleWord> feed(const QByteArray &data);
    int pendingBytes() const { return m_remainder.size(); }
    void reset() { m_remainder.clear(); }

private:
    QByteArray m_remainder;
};

} // namespace egt::ppk2::domain
