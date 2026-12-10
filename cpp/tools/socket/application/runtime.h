#pragma once

#include "tools/socket/application/dtos.h"
#include "tools/socket/application/facade.h"
#include "tools/socket/application/ports.h"

#include <QByteArray>
#include <QThread>

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace egt::socket {

class SocketWorker;

/// The socket-worker runtime: one thread owns the socket and its state.
///
/// Ownership model
/// ---------------
/// The worker is the only place a transport is created, opened, polled, written
/// or closed. State, counters and the published snapshot are guarded by one
/// mutex; other threads only post commands or read the snapshot.
///
/// No callback is ever made while the mutex is held: a listener may call
/// `snapshot()` or post another command, and holding the lock across the
/// callback would deadlock it. Idle means nothing to poll; an active socket is
/// polled every `pollIntervalSeconds` so a queued command is handled promptly.
///
/// The runtime never opens anything by itself. `requestOpen` posts a command
/// that came from a user action; until then the worker sleeps and no socket
/// exists.
class SocketRuntime {
public:
    explicit SocketRuntime(TransportFactory transportFactory, int commandCapacity = 32,
                           double pollIntervalSeconds = 0.02);
    ~SocketRuntime();

    SocketRuntime(const SocketRuntime &) = delete;
    SocketRuntime &operator=(const SocketRuntime &) = delete;

    /// Reserve the lifecycle and queue one open. Throws while one is active.
    void requestOpen(NetMode mode, const Endpoint &endpoint);

    /// Queue a close; a no-op while idle.
    void requestDisconnect();

    /// Queue a payload. Throws unless a connection is up and the queue has room.
    void requestSend(const QByteArray &data);

    /// The latest published snapshot (O(1)).
    NetSnapshot snapshot() const;

    /// Register `listener`; returns its unsubscriber. Listener callbacks run on
    /// the worker thread; the listener must outlive the subscription.
    Unsubscribe addListener(NetListener *listener);

    /// Forget every listener (shutdown).
    void dropListeners();

    /// Ask the worker to exit and close the socket; true when it ended in time.
    bool stop(double timeoutSeconds);

private:
    friend class SocketWorker;

    struct Command {
        enum class Kind { Open, Disconnect, Send };
        Kind kind = Kind::Disconnect;
        NetMode mode = NetMode::TcpClient;
        std::optional<Endpoint> endpoint;
        QByteArray data;
    };

    void kick();
    void drainCommands();
    void pollTick();
    void shutdownWorker();

    void handle(const Command &command);
    void handleOpen(const Command &command);
    void handleDisconnect();
    void handleSend(const QByteArray &data);
    void pollAccept(NetTransport &transport);
    void pollReceive(NetTransport &transport);
    void peerClosed();
    void failOpen(const QString &sentence);
    void failConnection(const QString &sentence);
    void closeTransport();

    NetMessage notice(const QString &text) const;
    void publish(const std::optional<NetMessage> &message = std::nullopt);

    TransportFactory m_transportFactory;
    int m_commandCapacity;
    double m_pollIntervalSeconds;

    mutable std::mutex m_mutex;
    std::condition_variable m_commandCv;
    std::condition_variable m_finishedCv;
    std::deque<Command> m_pending;
    std::vector<NetListener *> m_listeners;
    bool m_stop = false;
    bool m_finished = false;

    // Worker-owned, but mutated under m_mutex so snapshot() stays consistent.
    std::unique_ptr<NetTransport> m_transport;
    NetState m_state = NetState::Idle;
    std::optional<NetMode> m_mode;
    std::optional<Endpoint> m_endpoint;
    std::optional<QString> m_peer;
    std::optional<QString> m_error;
    quint64 m_rxBytes = 0;
    quint64 m_txBytes = 0;
    quint64 m_revision = 0;
    int m_clients = 0;
    NetSnapshot m_snapshot;

    QThread m_thread;
    SocketWorker *m_worker = nullptr;
};

} // namespace egt::socket
