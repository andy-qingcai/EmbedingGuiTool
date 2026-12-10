#pragma once

#include "tools/ppk2/application/clock.h"
#include "tools/ppk2/application/facade.h"
#include "tools/ppk2/application/ports.h"
#include "tools/ppk2/application/runtime.h"

#include <QString>

#include <memory>
#include <mutex>
#include <vector>

namespace egt::ppk2::application {

/// The PPK2 application facade: state machine, safety guards, listener fan-out.
///
/// One probe worker thread (ProbeRunner) exclusively owns the gateway, capture
/// writer, pipeline and statistics. The service only enqueues commands and
/// receives outcome hooks - which all run on the worker thread. State
/// preconditions are checked synchronously (raising InvalidSessionState /
/// ConfirmationRequired); device I/O happens on the worker.
class Ppk2Service : public Ppk2Api {
public:
    /// Takes ownership of the gateway and the capture repository (repository may
    /// be null: then measurements refuse to start with CaptureError).
    Ppk2Service(std::unique_ptr<ProbeGateway> gateway,
                std::unique_ptr<CaptureRepository> captureRepository, Clock *clock = nullptr,
                double statsIntervalS = 0.25, double readTimeoutS = 0.05,
                int readChunkBytes = 65536);
    ~Ppk2Service() override;

    QList<ProbeInfo> listDevices() override;
    void connectPort(const QString &port) override;
    void disconnectProbe() override;

    void setMode(MeasurementMode mode) override;
    void setSourceVoltage(int millivolts, bool confirmed = false) override;
    void setDutPower(bool on, bool confirmed = false) override;
    void setResistorRange(std::optional<int> range) override;
    void setSpikeFiltering(bool on) override;
    void setVdd(int millivolts) override;

    void startMeasurement() override;
    void stopMeasurement() override;

    ProbeSnapshot snapshot() const override;
    Unsubscribe subscribe(std::shared_ptr<ProbeListener> listener) override;
    void shutdown(double timeoutS = 3.0, double finalizeTimeoutS = 600.0) override;

private:
    struct ListenerRegistry {
        std::mutex mutex;
        std::vector<std::shared_ptr<ProbeListener>> listeners;
    };

    // Worker-thread hooks (the lock is taken here).
    void onOpenOk();
    void onOpenFailed(const QString &kind, const QString &message);
    void onPowerCommandSent(bool on);
    void onDeviceError(const QString &kind, const QString &message);
    void onSoftError(const QString &kind, const QString &message);
    void onStarted(const QString &captureId);
    void onStopped(std::optional<QString> path);
    void onClosed();
    void publishState();
    void publishStats();

    ProbeSnapshot buildSnapshotLocked() const;
    void requireRunning() const;
    void requireConnected(const QString &action) const;
    void forgetSessionLocked(bool keepCapturePath);

    void dispatchSamples(const SampleBatch &batch);
    void dispatchSnapshot(const ProbeSnapshot &snapshot);
    void dispatchStats(const ProbeSnapshot &snapshot);

    std::unique_ptr<ProbeGateway> m_gateway;
    std::unique_ptr<CaptureRepository> m_captureRepository;
    bool m_hasCaptureRepository = false;
    std::unique_ptr<Clock> m_ownedClock;
    Clock *m_clock = nullptr;
    std::shared_ptr<ListenerRegistry> m_registry = std::make_shared<ListenerRegistry>();

    mutable std::recursive_mutex m_lock;
    bool m_shutDown = false;
    bool m_discovering = false;
    mutable quint64 m_revision = 0;

    ProbeState m_state = ProbeState::Disconnected;
    std::optional<QString> m_port;
    std::optional<QString> m_pendingPort;
    std::optional<DeviceIdentity> m_identity;
    std::optional<MeasurementMode> m_mode;
    std::optional<int> m_sourceMv;
    bool m_dutPower = false;
    bool m_powerOffPending = false;
    bool m_dutPowerMayPersist = false;
    std::optional<int> m_resistorRange;
    bool m_spikeFiltering = true;
    int m_vddMv = 5000;
    std::optional<ProbeErrorInfo> m_error;
    std::optional<QString> m_capturePath;

    std::unique_ptr<ProbeRunner> m_runner;
};

} // namespace egt::ppk2::application
