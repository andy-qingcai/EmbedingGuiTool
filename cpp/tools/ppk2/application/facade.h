#pragma once

#include "tools/ppk2/application/dtos.h"

#include <QString>

#include <functional>
#include <memory>
#include <optional>

namespace egt::ppk2::application {

/// Key under which the composition root publishes the PPK2 api.
inline constexpr char kServiceKey[] = "egt.ppk2.api";

using Unsubscribe = std::function<void()>;

/// Observer of the probe session. All methods are called on the probe worker thread.
class ProbeListener {
public:
    virtual ~ProbeListener() = default;
    /// Processed samples of a running measurement, in stream order.
    virtual void onSamples(const SampleBatch &batch) = 0;
    /// State, configuration, capture or error changed.
    virtual void onSnapshot(const ProbeSnapshot &snapshot) = 0;
    /// Running statistics refresh while measuring; throttled to about 4 Hz.
    virtual void onStats(const ProbeSnapshot &snapshot) = 0;
};

/// Use cases of the PPK2 context, as seen by the display. Widgets depend on this
/// protocol and receive an implementation by injection - never on the USB port,
/// threads or files.
///
/// Hardware safety: switching DUT power on, and changing the source voltage while
/// DUT power is on, raise ConfirmationRequired unless called with confirmed=true.
/// Device RESET (0x20) is not offered at all.
class Ppk2Api {
public:
    virtual ~Ppk2Api() = default;

    // -- discovery and connection ------------------------------------------------
    virtual QList<ProbeInfo> listDevices() = 0;
    virtual void connectPort(const QString &port) = 0;
    virtual void disconnectProbe() = 0;

    // -- device configuration (requires CONNECTED) --------------------------------
    virtual void setMode(MeasurementMode mode) = 0;
    virtual void setSourceVoltage(int millivolts, bool confirmed = false) = 0;
    virtual void setDutPower(bool on, bool confirmed = false) = 0;
    virtual void setResistorRange(std::optional<int> range) = 0;
    virtual void setSpikeFiltering(bool on) = 0;
    virtual void setVdd(int millivolts) = 0;

    // -- measurement ---------------------------------------------------------------
    virtual void startMeasurement() = 0;
    virtual void stopMeasurement() = 0;

    // -- observation ---------------------------------------------------------------
    virtual ProbeSnapshot snapshot() const = 0;
    virtual Unsubscribe subscribe(std::shared_ptr<ProbeListener> listener) = 0;
    virtual void shutdown(double timeoutS = 3.0, double finalizeTimeoutS = 600.0) = 0;
};

} // namespace egt::ppk2::application
