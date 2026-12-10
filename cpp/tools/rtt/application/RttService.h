#pragma once

#include "application/RttFacade.h"
#include "application/RttPorts.h"
#include "domain/Layout.h"

#include <QByteArray>
#include <QVector>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace egt::rtt {

/// The RTT application service: synchronous checks, one worker, one GDB session.
///
/// One ``rtt-worker`` thread owns the GDB session, the parsed control block and
/// the polling loop. The caller checks arguments and state synchronously,
/// enqueues a command and returns; the outcome is published through the
/// listeners and the snapshot.
///
/// The lock guards the published state, the session handle and the listener
/// list. It is never held while the socket is read, a listener runs, or a
/// session is closed - a GUI callback may call ``snapshot()`` and must not wait
/// for a GDB round-trip.
class RttService : public RttApi {
public:
    explicit RttService(std::unique_ptr<RttSessionFactory> factory,
                        int pollIntervalMs = 20,
                        int statsIntervalMs = 250,
                        int maxScanBytes = MaxScanBytes,
                        int readChunkBytes = ReadChunkBytes);
    ~RttService() override;

    RttRequestResult connect(const QString &host, int port) override;
    RttRequestResult disconnect() override;
    RttRequestResult scan(quint64 start, int size) override;
    RttRequestResult startStreaming() override;
    RttRequestResult stopStreaming() override;
    RttRequestResult write(int channel, const QByteArray &data) override;

    RttSnapshot snapshot() const override;
    RttUnsubscribe subscribe(RttListener *listener) override;

    void shutdown(int timeoutMs = 3000) override;

private:
    struct DisconnectSignal {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };

    struct Command {
        enum class Kind { Connect, Disconnect, Scan, Start, Stop, Write, StopWorker };
        Kind kind = Kind::Stop;
        QString host;
        int port = 0;
        quint64 start = 0;
        int size = 0;
        int channel = 0;
        QByteArray data;
        std::shared_ptr<DisconnectSignal> disconnectSignal;
    };

    enum class PostResult { Accepted, Full, Shutdown };

    PostResult post(Command command);
    void postStop();

    void run();
    void execute(const Command &command);

    void handleConnect(const QString &host, int port);
    void handleScan(quint64 start, int size);
    void handleStart();
    void handleStop();
    void handleWrite(int channel, const QByteArray &data);
    void disconnectNow();

    void pollIfDue();
    void pollOnce();
    void maybePublishStats(qint64 nowMonotonicNs);
    void fail(const QString &message);

    void closeSession();

    bool streaming() const;

    RttSnapshot publish(bool stats);
    RttSnapshot snapshotLocked() const;
    QVector<RttListener *> listenersLocked() const;
    void emitData(const RttDataEvent &event);
    void log(const QString &level, const QString &message);
    void resetAfterStop();

    bool onWorkerThread() const;
    bool waitFinished(int timeoutMs);
    void joinWorker();

    std::unique_ptr<RttSessionFactory> m_factory;
    int m_pollIntervalMs;
    int m_statsIntervalMs;
    int m_maxScanBytes;
    int m_readChunkBytes;
    qint64 m_pollIntervalNs = 0;
    qint64 m_statsIntervalNs = 0;

    mutable std::mutex m_mutex;
    std::condition_variable m_commandReady;
    std::condition_variable m_finishedCv;
    std::deque<Command> m_commands;
    static constexpr int MaxCommands = 256;

    std::thread m_worker;
    bool m_finished = false;
    bool m_shutDown = false;
    std::shared_ptr<bool> m_alive;

    // ---- state guarded by m_mutex -----------------------------------------
    QVector<RttListener *> m_listeners;
    RttState m_state = RttState::Disconnected;
    QString m_host = QString::fromLatin1(DefaultHost);
    int m_port = DefaultPort;
    bool m_connected = false;
    std::shared_ptr<RttControlBlock> m_controlBlock;
    std::shared_ptr<RttSessionPort> m_session;
    bool m_streaming = false;
    quint64 m_rxBytes = 0;
    quint64 m_txBytes = 0;
    quint64 m_polls = 0;
    bool m_hasError = false;
    QString m_error;
    quint64 m_revision = 0;
    RttSnapshot m_snapshot;

    // ---- worker-owned ------------------------------------------------------
    qint64 m_lastPollNs = 0;
    qint64 m_lastStatsNs = 0;
    bool m_statsDirty = false;
};

} // namespace egt::rtt
