#pragma once

#include "tools/imu/application/Dtos.h"

#include <QString>

#include <functional>

namespace egt::imu::application {

/// Display-stage observer. `onSnapshot` runs on the worker thread; the bridge
/// only enqueues. `onOutcome` and `onLog` follow the same rule.
class ImuListener {
public:
    virtual ~ImuListener() = default;
    virtual void onSnapshot(const ImuSnapshot &snapshot) = 0;
    virtual void onOutcome(const CommandOutcome &outcome) = 0;
    virtual void onLog(const QString &line) = 0;
};

using Unsubscribe = std::function<void()>;

/// The tool's use-case facade; presentation talks to nothing else.
///
/// Every method runs on the GUI thread. Synchronous validation failures throw
/// `std::runtime_error` with a Chinese message; asynchronous outcomes (ACK,
/// calibration result, timeouts, source errors) are reported through listeners.
class ImuApi {
public:
    virtual ~ImuApi() = default;

    virtual QList<SourceChoice> listSources() = 0;
    virtual bool isEndpointBusy(const QString &endpoint) = 0;

    /// Attach to an already-open serial session. Does not open hardware.
    virtual void attachSource(const QString &choiceId) = 0;
    /// Open a serial port at the requested baud rate (explicit user action) and
    /// attach. The tool owns the session and closes it on detach/shutdown.
    virtual QString openSerial(const QString &endpoint, int baudRate, bool capture) = 0;
    /// Detach from the current source; closes only a session the tool opened.
    virtual void detachSource() = 0;

    virtual void startSimulator(int rateHz) = 0;
    virtual void stopSimulator() = 0;
    virtual bool simulatorActive() const = 0;

    /// `arg` is the GYRO_CAL duration in 100 ms units; ignored by the others.
    virtual void sendCommand(CommandAction action, int arg = 0) = 0;

    virtual ImuSnapshot snapshot() = 0;
    virtual Unsubscribe subscribe(ImuListener *listener) = 0;
    virtual void shutdown(double timeoutS = 2.0) = 0;
};

} // namespace egt::imu::application
