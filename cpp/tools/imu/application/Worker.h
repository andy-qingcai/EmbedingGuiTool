#pragma once

#include "tools/imu/application/Dtos.h"
#include "tools/imu/domain/AmspProtocol.h"
#include "tools/imu/domain/AttitudeFilter.h"
#include "tools/imu/domain/SampleHistory.h"

#include <QByteArray>
#include <QString>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace egt::imu::application {

/// Parsing/aggregation worker. It exclusively owns the AMSP parser, the bounded
/// sample history, the attitude filter and the pending-command bookkeeping, so
/// none of those need locks. Bytes arrive through a bounded queue; snapshots
/// leave at ~30 Hz through `Hooks`.
///
/// The source port is never touched after `ingest` returns: a timeout that will
/// be retried asks the owner (service) to resend through `onResend`, because the
/// serial tool's send path belongs to the GUI thread.
class ImuWorker {
public:
    static constexpr int kChartWindow = 600;
    static constexpr int kMaxQueuedChunks = 256;
    static constexpr int kMaxQueuedBytes = 1024 * 1024;

    struct Hooks {
        std::function<void(const ImuSnapshot &)> onSnapshot;
        std::function<void(const CommandOutcome &)> onOutcome;
        std::function<void(const QString &)> onLog;
        std::function<void(const QByteArray &)> onResend = [](const QByteArray &) {};
    };

    ImuWorker(Hooks hooks, int ackTimeoutMs = 500, int maxRetries = 2,
              int publishIntervalMs = 33);
    ~ImuWorker();

    ImuWorker(const ImuWorker &) = delete;
    ImuWorker &operator=(const ImuWorker &) = delete;

    void start();
    /// Stops the worker and waits up to `timeoutS`; false when it is still
    /// draining (the destructor then joins unconditionally).
    bool stop(double timeoutS = 2.0);

    // Thread-safe entry points.
    void ingest(const QByteArray &bytes);
    void setSource(bool open, const QString &label, bool simulator);
    void resetSession();
    /// Registers the pending command and returns once the worker has done so
    /// (bounded wait). Registering before the caller sends prevents a fast ACK
    /// from racing the bookkeeping.
    bool trackCommand(CommandAction action, quint8 cmdType, quint8 seq,
                      const QByteArray &frame);
    void cancelCommand(quint8 seq);
    ImuSnapshot snapshot() const;

private:
    struct TrackAck {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };

    struct Pending {
        CommandAction action = CommandAction::StartStream;
        quint8 cmdType = 0;
        quint8 seq = 0;
        QByteArray frame;
        int retriesLeft = 0;
        std::chrono::steady_clock::time_point deadline;
    };

    struct Command {
        enum class Kind { SetSource, Reset, Track, Cancel, Stop };
        Kind kind = Kind::Stop;
        bool open = false;
        bool simulator = false;
        QString label;
        Pending pending;
        quint8 seq = 0;
        std::shared_ptr<TrackAck> ack;
    };

    void run();
    void processCommands();
    void processBytes();
    void processFrames(const QList<domain::Frame> &frames);
    void handleFrame(const domain::Frame &frame);
    void handleSample(const domain::ImuSample &sample);
    void handleStatus(const domain::Status &status);
    void handleAck(const domain::Ack &ack);
    void handleCalResult(const domain::CalResult &result);
    void handleParam(const domain::ParamValue &value);
    void checkTimeouts();
    void publish();
    void resetState();
    void requestStop();
    void emitOutcome(const CommandOutcome &outcome);
    void log(const QString &line);
    void enqueue(Command command);

    Hooks m_hooks;
    int m_ackTimeoutMs = 500;
    int m_maxRetries = 2;
    int m_publishIntervalMs = 33;

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<QByteArray> m_bytes;
    int m_queuedBytes = 0;
    quint64 m_droppedBytes = 0;
    std::deque<Command> m_commands;
    bool m_stopRequested = false;

    std::thread m_thread;
    bool m_started = false;

    std::mutex m_exitMutex;
    std::condition_variable m_exitCv;
    bool m_exited = false;

    // Worker-thread-owned state.
    domain::FrameParser m_parser;
    domain::SampleHistory m_history;
    domain::ComplementaryAttitude m_attitude;
    std::deque<Pending> m_pending;
    bool m_hasLastSample = false;
    quint32 m_lastDeviceTimeMs = 0;
    std::chrono::steady_clock::time_point m_lastSampleAt;
    std::chrono::steady_clock::time_point m_lastPublish;
    bool m_sourceOpen = false;
    bool m_simulator = false;
    QString m_sourceLabel;
    QString m_lastOutcomeText;
    bool m_hasStatus = false;
    quint8 m_deviceState = 0;
    quint8 m_errorFlags = 0;
    quint16 m_fwVersion = 0;
    quint16 m_hwId = 0;
    quint16 m_deviceRateHz = 0;
    quint32 m_uptimeMs = 0;
    double m_statusTempC = 0.0;
    quint64 m_badFrames = 0;
    bool m_quatSeen = false;

    mutable std::mutex m_mirrorMutex;
    ImuSnapshot m_mirror;
};

} // namespace egt::imu::application
