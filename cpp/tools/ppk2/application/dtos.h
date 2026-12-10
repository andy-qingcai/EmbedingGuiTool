#pragma once

#include "tools/ppk2/domain/model.h"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QVector>

#include <optional>

namespace egt::ppk2::application {

using domain::DeviceIdentity;
using domain::MeasurementMode;
using domain::PowerStats;

/// A contiguous run of samples produced by one read (the PROCESSING output).
///
/// `currentUa` holds one entry per sample (NaN marks a lost sample the device
/// counter reported); `logic` holds the 8 logic inputs of each sample. Both are
/// read-only after construction. `startIndex` positions the run in the
/// measurement, so `startIndex / kSampleRateHz` is its time in seconds.
struct SampleBatch {
    qint64 startIndex = 0;
    QVector<float> currentUa;
    QByteArray logic;
    int missed = 0;
    qint64 timestampNs = 0;

    SampleBatch() = default;
    SampleBatch(qint64 startIndex, QVector<float> currentUa, QByteArray logic, int missed,
                qint64 timestampNs)
        : startIndex(startIndex)
        , currentUa(std::move(currentUa))
        , logic(std::move(logic))
        , missed(missed)
        , timestampNs(timestampNs)
    {
        if (this->currentUa.size() != this->logic.size()) {
            throw std::invalid_argument(
                "SampleBatch needs one logic byte per sample");
        }
    }

    int size() const { return currentUa.size(); }
    bool isEmpty() const { return currentUa.isEmpty(); }
    double durationS() const { return static_cast<double>(size()) / domain::kSampleRateHz; }
};

/// Lifecycle of the probe connection.
enum class ProbeState { Disconnected, Connecting, Connected, Streaming, Error };

QString probeStateName(ProbeState state);

inline bool isConnected(ProbeState state)
{
    return state == ProbeState::Connected || state == ProbeState::Streaming;
}

/// One PPK2 port the discovery found.
struct ProbeInfo {
    QString device;
    QString description;

    QString displayName() const
    {
        return description.isEmpty() ? device
                                     : QStringLiteral("%1 - %2").arg(device, description);
    }
};

/// Why the probe is in (or went through) the ERROR state.
struct ProbeErrorInfo {
    QString kind;
    QString message;
    qint64 atNs = 0;
};

/// Immutable view of the probe session at a moment in time.
struct ProbeSnapshot {
    quint64 revision = 0;
    ProbeState state = ProbeState::Disconnected;
    std::optional<QString> port;
    std::optional<DeviceIdentity> identity;
    std::optional<MeasurementMode> mode;
    std::optional<int> sourceMv;
    bool dutPower = false;
    std::optional<int> resistorRange;
    bool spikeFiltering = true;
    int vddMv = 5000;
    PowerStats stats;
    std::optional<QString> capturePath;
    bool captureActive = false;
    std::optional<QString> captureId;
    std::optional<ProbeErrorInfo> error;
    /// True when nothing confirms the DUT is unpowered although no connection
    /// is live. Cleared only by a power command the probe is known to have taken.
    bool dutPowerMayPersist = false;

    std::optional<bool> isCalibrated() const
    {
        if (!identity.has_value()) {
            return std::nullopt;
        }
        return identity->calibrated;
    }
};

} // namespace egt::ppk2::application

Q_DECLARE_METATYPE(egt::ppk2::application::SampleBatch)
Q_DECLARE_METATYPE(egt::ppk2::application::ProbeSnapshot)
