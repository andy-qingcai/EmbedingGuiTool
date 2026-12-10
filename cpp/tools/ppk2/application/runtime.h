#pragma once

#include "tools/ppk2/application/clock.h"
#include "tools/ppk2/application/dtos.h"
#include "tools/ppk2/application/ports.h"

#include <QMutex>
#include <QString>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace egt::ppk2::application {

class SamplePipeline;
class RunningStats;

/// Command poll budget used as the drain-read timeout at stop.
inline constexpr double kStopDrainTimeoutS = 0.05;
/// Wall-clock cap for a blocking listDevices round-trip.
inline constexpr double kDiscoverTimeoutS = 10.0;

/// Blocking-discovery exchange: the caller waits until the worker completes it.
struct DiscoverExchange {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    QList<QString> ports;
    std::optional<GatewayError> error;

    void complete(QList<QString> found, std::optional<GatewayError> failure)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            ports = std::move(found);
            error = std::move(failure);
            done = true;
        }
        cv.notify_all();
    }

    /// Waits up to `seconds`; returns true when the worker answered.
    bool wait(double seconds)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::duration<double>(std::max(0.0, seconds)),
                           [this] { return done; });
    }
};

/// Outbound callbacks, injected by the service (called on the worker thread).
struct RunnerHooks {
    std::function<void()> onOpenOk;
    std::function<void(QString kind, QString message)> onOpenFailed;
    std::function<void(QString kind, QString message)> onDeviceError;
    std::function<void(QString kind, QString message)> onSoftError;
    std::function<void(QString captureId)> onStarted;
    std::function<void(std::optional<QString> path)> onStopped;
    std::function<void(const SampleBatch &batch)> onSamples;
    std::function<void()> publishState;
    std::function<void()> publishStats;
    /// The probe took a DUT power command without a gateway error - the only
    /// confirmation the device gives. `(on)` is what was sent.
    std::function<void(bool)> onPowerCommandSent = [](bool) {};
    /// The worker closed the gateway and is about to exit; always the last hook.
    std::function<void()> onClosed = [] {};
};

/// One probe's worker thread and its exclusively owned state.
///
/// The runner owns the gateway, capture writer, processing pipeline and running
/// statistics; no other thread touches them, so none of them need locks.
/// Commands enter through a queue; outcomes flow out through service-injected
/// hooks. A failure is caught inside the loop and converted into a session event;
/// the thread never dies silently.
class ProbeRunner {
public:
    ProbeRunner(std::unique_ptr<ProbeGateway> gateway,
                std::unique_ptr<CaptureRepository> captureRepository, Clock *clock,
                RunnerHooks hooks, double statsIntervalS = 0.25,
                double readTimeoutS = 0.05, int readChunkBytes = 65536);
    ~ProbeRunner();

    void start();
    /// Wait for the worker to exit; true once it is gone, false if still alive.
    bool join(double timeoutS);

    // Mirrors for the service (thread-safe single-value reads).
    std::optional<DeviceIdentity> identity() const;
    PowerStats latestStats() const;
    bool captureActive() const;
    std::optional<QString> captureId() const;

    void enqueueConnect(const QString &port);
    void enqueueDisconnect();
    void enqueueSetMode(MeasurementMode mode);
    void enqueueSetSourceVoltage(domain::SourceVoltage voltage);
    void enqueueSetDutPower(bool on);
    void enqueueSetResistorRange(std::optional<int> range);
    void enqueueSetSpikeFiltering(bool on);
    void enqueueSetVdd(int vddMv);
    void enqueueStart(MeasurementMode mode, int vddMv);
    void enqueueStop();
    std::shared_ptr<DiscoverExchange> newDiscover();
    void enqueueDiscover(std::shared_ptr<DiscoverExchange> exchange);
    void enqueueClose();

private:
    enum class CommandType {
        Connect,
        Disconnect,
        SetMode,
        SetSourceVoltage,
        SetDutPower,
        SetResistorRange,
        SetSpikeFiltering,
        SetVdd,
        Start,
        Stop,
        Discover,
        Close,
    };

    struct Command {
        CommandType type = CommandType::Close;
        QString port;
        MeasurementMode mode = MeasurementMode::Ampere;
        int value = 0;
        bool on = false;
        std::optional<int> range;
        std::shared_ptr<DiscoverExchange> discover;
    };

    void run();
    bool step();
    bool commandStep(bool block);
    void handleCommand(const Command &command);
    void closeFlow();
    void connectCommand(const Command &command);
    void disconnectCommand();
    void startCommand(const Command &command);
    void measureStep();
    void ingest(const QByteArray &data);
    void statsStep();
    void stopMeasurement(bool finalize);
    std::optional<QString> finalizeCapture();
    void captureSoftFailed(CaptureWriter *writer, const QString &reason);
    void recordCaptureError(const QString &message);
    void abortCaptureQuietly();
    void abortWriterQuietly(CaptureWriter *writer);
    bool gatewayOp(const QString &action, const std::function<void()> &call);
    void deviceFailed(const QString &action, const GatewayError &error);
    void deviceError(const QString &kind, const QString &message);
    void closeGatewayQuietly();
    void discoverCommand(const std::shared_ptr<DiscoverExchange> &exchange);
    void parkAfterBug();

    std::unique_ptr<ProbeGateway> m_gateway;
    std::unique_ptr<CaptureRepository> m_captureRepository;
    Clock *m_clock = nullptr;
    RunnerHooks m_hooks;
    qint64 m_statsIntervalNs = 250'000'000;
    double m_readTimeoutS = 0.05;
    int m_readChunkBytes = 65536;

    mutable std::mutex m_commandMutex;
    std::condition_variable m_commandCv;
    std::deque<Command> m_commands;

    std::thread m_thread;
    mutable std::mutex m_exitMutex;
    std::condition_variable m_exitCv;
    bool m_exited = false;
    bool m_threadStarted = false;

    bool m_measuring = false;
    bool m_parked = false;

    // measurement-owned state (worker thread only)
    std::unique_ptr<SamplePipeline> m_pipeline;
    std::unique_ptr<RunningStats> m_stats;
    std::unique_ptr<CaptureWriter> m_writer;
    std::optional<domain::CaptureMeta> m_captureMeta;
    int m_vddMv = 5000;
    qint64 m_lastStatsMonoNs = 0;
    bool m_dataSinceStats = false;

    // mirrors for the service
    mutable std::mutex m_mirrorMutex;
    std::optional<DeviceIdentity> m_identity;
    PowerStats m_latestStats;
    bool m_captureActive = false;
    std::optional<QString> m_captureId;
};

} // namespace egt::ppk2::application
