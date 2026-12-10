#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>

namespace egt::ppk2::domain {

/// Regulator range of the PPK2 (official 800-5000 mV).
inline constexpr int kVddMinMv = 800;
inline constexpr int kVddMaxMv = 5000;
/// Five calibrated current ranges (R0..R4).
inline constexpr int kRangeCount = 5;
/// Eight logic inputs per sample word.
inline constexpr int kLogicChannels = 8;
/// MEAS_COUNTER = mask(6, 18): the mod-64 sample counter of the stream.
inline constexpr int kCounterMod = 64;
/// Official adcSamplingTimeUs = 10 -> 100 kSa/s sample axis.
inline constexpr double kSampleRateHz = 100000.0;
inline constexpr double kSamplePeriodS = 1.0 / kSampleRateHz;

/// Base class of every error raised on purpose in the PPK2 context.
class Ppk2Error : public std::runtime_error {
public:
    explicit Ppk2Error(const QString &message)
        : std::runtime_error(message.toStdString())
        , m_message(message)
    {
    }
    QString message() const { return m_message; }

private:
    QString m_message;
};

/// The operation is not allowed in the probe's current state.
class InvalidSessionState : public Ppk2Error {
public:
    using Ppk2Error::Ppk2Error;
};

/// A hardware power operation was requested without the mandatory confirmation.
class ConfirmationRequired : public Ppk2Error {
public:
    using Ppk2Error::Ppk2Error;
};

/// 0x11 SET_POWER_MODE parameter (1 = ampere meter, 2 = source meter).
enum class MeasurementMode { Ampere = 1, Source = 2 };

inline QString modeName(MeasurementMode mode)
{
    return mode == MeasurementMode::Source ? QStringLiteral("SOURCE") : QStringLiteral("AMPERE");
}

inline QString modeLabel(MeasurementMode mode)
{
    return mode == MeasurementMode::Source ? QStringLiteral("源表 (SOURCE)")
                                           : QStringLiteral("电流表 (AMPERE)");
}

/// Device identification and calibration state from the metadata reply.
struct DeviceIdentity {
    std::optional<int> hwCode;
    double ia = std::numeric_limits<double>::quiet_NaN();
    bool calibrated = false;
    int vddMv = 5000;
    std::optional<int> firmwareMode;
    QString raw;

    bool operator==(const DeviceIdentity &other) const
    {
        const auto sameIa = (std::isnan(ia) && std::isnan(other.ia))
            || (std::isfinite(ia) && std::isfinite(other.ia) && ia == other.ia);
        return hwCode == other.hwCode && sameIa && calibrated == other.calibrated
            && vddMv == other.vddMv && firmwareMode == other.firmwareMode && raw == other.raw;
    }
};

/// Conversion coefficients of the 5 current ranges (metadata R/GS/GI/O/S/I/UG).
struct CalibrationTable {
    std::array<double, kRangeCount> r{1031.64, 101.65, 10.15, 0.94, 0.043};
    std::array<double, kRangeCount> gs{1.0, 1.0, 1.0, 1.0, 1.0};
    std::array<double, kRangeCount> gi{1.0, 1.0, 1.0, 1.0, 1.0};
    std::array<double, kRangeCount> o{0.0, 0.0, 0.0, 0.0, 0.0};
    std::array<double, kRangeCount> s{0.0, 0.0, 0.0, 0.0, 0.0};
    std::array<double, kRangeCount> i{0.0, 0.0, 0.0, 0.0, 0.0};
    std::array<double, kRangeCount> ug{1.0, 1.0, 1.0, 1.0, 1.0};

    /// A copy with one coefficient replaced (R = 0 counts as bad calibration, ignored).
    /// Throws std::invalid_argument on an unknown field or an index outside 0..4.
    CalibrationTable overridden(const QString &field, int index, double value) const;

    bool operator==(const CalibrationTable &other) const
    {
        return r == other.r && gs == other.gs && gi == other.gi && o == other.o && s == other.s
            && i == other.i && ug == other.ug;
    }
    bool operator!=(const CalibrationTable &other) const { return !(*this == other); }
};

/// Regulator output voltage, clamped to 800-5000 mV like the official app.
struct SourceVoltage {
    explicit SourceVoltage(int millivolts);

    int millivolts = kVddMinMv;

    /// 0x0D REGULATOR_SET payload (b1, b2) per the official formula.
    std::pair<int, int> encoded() const;
};

/// One 4-byte little-endian sample word of the measurement stream.
struct SampleWord {
    int adc14 = 0; ///< (word & 0x3FFF) * 4 (official convention)
    int range = 0;
    int counter = 0;
    int logic = 0;

    static SampleWord fromUint32(quint32 word);
};

/// Samples missing between two consecutive words (0 = continuous), mod-64 counter.
int counterGap(std::optional<int> previous, int current);

/// Metadata of one capture - field names byte-compatible with ppk2_mcp's npz meta.
struct CaptureMeta {
    QString captureId; ///< ASCII: ^[A-Za-z0-9_][A-Za-z0-9._-]*$
    QString mode;
    int vddMv = 0;
    double sampleRate = 0.0;
    qint64 nSamples = 0;
    double startedAt = 0.0; ///< wall clock, seconds since the epoch
    double durationS = 0.0;
    qint64 missedSamples = 0;
    bool calibrated = false;
    std::optional<int> hwCode;
    QString path;

    /// The full shared key set (also the accepted update_meta field set).
    static QStringList fieldNames();
    QJsonObject toJson() const;
    /// Strict read of the shared JSON object (all fields required except path).
    static CaptureMeta fromJson(const QJsonObject &object, bool *ok, QString *error = nullptr);
};

/// Running power statistics of a measurement (currents uA, charge uC, energy uJ).
struct PowerStats {
    qint64 nSamples = 0; ///< every sample on the axis, NaN placeholders included
    double durationS = 0.0;
    /// NaN once samples arrived of which not one was finite; 0.0 only before any sample.
    double meanUa = 0.0;
    std::optional<double> minUa;
    std::optional<double> maxUa;
    double chargeUc = 0.0;
    double energyUj = 0.0;
    qint64 missedSamples = 0;
    double measuredRateHz = 0.0;

    /// Fraction of the sample axis the device counter reported as lost:
    /// missed / n_samples (n includes the NaN placeholders).
    double missedRatio() const
    {
        return nSamples ? static_cast<double>(missedSamples) / static_cast<double>(nSamples)
                        : 0.0;
    }
};

/// NaN/Inf become nullptr (for display and JSON-safe summaries).
std::optional<double> finiteOrNone(std::optional<double> value);

} // namespace egt::ppk2::domain
