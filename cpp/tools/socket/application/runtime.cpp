#include "tools/socket/application/runtime.h"

#include "tools/socket/application/messages.h"
#include "tools/socket/domain/errors.h"

#include <QDateTime>
#include <QMetaObject>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <chrono>

namespace egt::socket {
namespace {

qint64 nowNs()
{
    return QDateTime::currentMSecsSinceEpoch() * 1'000'000;
}

} // namespace

/// Lives on the socket worker thread. Owns the poll timer; every method below
/// runs on that thread (queued invocations from the runtime).
class SocketWorker final : public QObject {
public:
    SocketWorker(SocketRuntime *runtime, int pollIntervalMs)
        : m_runtime(runtime), m_pollIntervalMs(std::max(pollIntervalMs, 1))
    {
    }

    void start()
    {
        m_timer = new QTimer(this);
        m_timer->setInterval(m_pollIntervalMs);
        QObject::connect(m_timer, &QTimer::timeout, this, [this]() { m_runtime->pollTick(); });
        m_timer->start();
        m_runtime->drainCommands();
    }

    void wake() { m_runtime->drainCommands(); }

    void shutdown()
    {
        if (m_timer != nullptr) {
            m_timer->stop();
        }
        m_runtime->shutdownWorker();
        QThread::currentThread()->quit();
    }

private:
    SocketRuntime *m_runtime = nullptr;
    QTimer *m_timer = nullptr;
    int m_pollIntervalMs = 20;
};

SocketRuntime::SocketRuntime(TransportFactory transportFactory, int commandCapacity,
                             double pollIntervalSeconds)
    : m_transportFactory(std::move(transportFactory)),
      m_commandCapacity(std::max(commandCapacity, 1)),
      m_pollIntervalSeconds(pollIntervalSeconds)
{
    if (!m_transportFactory) {
        throw std::invalid_argument("transport factory must be set");
    }
    if (!(m_pollIntervalSeconds > 0.0)) {
        throw std::invalid_argument("poll_interval_s must be > 0");
    }

    const int intervalMs = std::max(1, static_cast<int>(m_pollIntervalSeconds * 1000.0));
    m_thread.setObjectName(QStringLiteral("socket-worker"));
    m_worker = new SocketWorker(this, intervalMs);
    m_worker->moveToThread(&m_thread);
    m_thread.start();
    QMetaObject::invokeMethod(
        m_worker, [worker = m_worker]() { worker->start(); }, Qt::QueuedConnection);
}

SocketRuntime::~SocketRuntime()
{
    stop(3.0);
    if (m_thread.isRunning()) {
        m_thread.quit();
        m_thread.wait();
    }
    delete m_worker;
    m_worker = nullptr;
}

// ---- caller-thread surface ---------------------------------------------------------

void SocketRuntime::requestOpen(NetMode mode, const Endpoint &endpoint)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_state != NetState::Idle) {
            throw AlreadyActiveError(messages::alreadyActive(m_mode, m_endpoint).toStdString());
        }
        if (static_cast<int>(m_pending.size()) >= m_commandCapacity) {
            throw SocketToolError(messages::queueFull(m_commandCapacity).toStdString());
        }
        m_state = NetState::Connecting;
        m_mode = mode;
        m_endpoint = endpoint;
        m_peer.reset();
        m_error.reset();
        m_rxBytes = 0;
        m_txBytes = 0;
        m_clients = 0;
        Command command;
        command.kind = Command::Kind::Open;
        command.mode = mode;
        command.endpoint = endpoint;
        m_pending.push_back(std::move(command));
    }
    m_commandCv.notify_all();
    kick();
}

void SocketRuntime::requestDisconnect()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_state == NetState::Idle) {
            return;
        }
        if (static_cast<int>(m_pending.size()) >= m_commandCapacity) {
            throw SocketToolError(messages::queueFull(m_commandCapacity).toStdString());
        }
        Command command;
        command.kind = Command::Kind::Disconnect;
        m_pending.push_back(std::move(command));
    }
    m_commandCv.notify_all();
    kick();
}

void SocketRuntime::requestSend(const QByteArray &data)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_state != NetState::Connected) {
            throw NotConnectedError(messages::notConnected().toStdString());
        }
        if (data.isEmpty()) {
            throw SocketToolError(messages::emptyPayload().toStdString());
        }
        if (static_cast<int>(m_pending.size()) >= m_commandCapacity) {
            throw SocketToolError(messages::queueFull(m_commandCapacity).toStdString());
        }
        Command command;
        command.kind = Command::Kind::Send;
        command.data = data;
        m_pending.push_back(std::move(command));
    }
    m_commandCv.notify_all();
    kick();
}

NetSnapshot SocketRuntime::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

Unsubscribe SocketRuntime::addListener(NetListener *listener)
{
    if (listener == nullptr) {
        return []() {};
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_listeners.push_back(listener);
    }
    return [this, listener]() {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = std::find(m_listeners.begin(), m_listeners.end(), listener);
        if (it != m_listeners.end()) {
            m_listeners.erase(it);
        }
    };
}

void SocketRuntime::dropListeners()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.clear();
}

bool SocketRuntime::stop(double timeoutSeconds)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_finished) {
            return true;
        }
        m_stop = true;
    }
    m_commandCv.notify_all();

    if (m_thread.isRunning()) {
        if (QThread::currentThread() == &m_thread) {
            // Not a supported call path (a listener must never stop the
            // runtime); do the work directly rather than deadlocking.
            m_worker->shutdown();
        } else {
            QMetaObject::invokeMethod(
                m_worker, [worker = m_worker]() { worker->shutdown(); },
                Qt::BlockingQueuedConnection);
        }
    }

    bool ended = false;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_finishedCv.wait_for(lock, std::chrono::duration<double>(std::max(timeoutSeconds, 0.0)),
                              [this]() { return m_finished; });
        ended = m_finished;
    }
    if (m_thread.isRunning()) {
        m_thread.quit();
        m_thread.wait(static_cast<unsigned long>(std::max(timeoutSeconds, 0.0) * 1000.0));
    }
    // The worker only blocks on bounded socket waits (<= 3 s for a dial); wait
    // for it rather than leaking a thread that may still call listeners.
    if (m_thread.isRunning()) {
        m_thread.wait();
    }
    return ended;
}

void SocketRuntime::kick()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop || m_worker == nullptr) {
            return;
        }
    }
    // Deliberately not gated on QThread::isRunning(): the thread may still be
    // starting when the first command is posted, and the queued invocation is
    // delivered as soon as its event loop runs. The worker object lives until
    // the runtime is destroyed, so this pointer never dangles.
    QMetaObject::invokeMethod(
        m_worker, [worker = m_worker]() { worker->wake(); }, Qt::QueuedConnection);
}

// ---- worker loop -------------------------------------------------------------------

void SocketRuntime::drainCommands()
{
    for (;;) {
        Command command;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stop || m_pending.empty()) {
                return;
            }
            command = std::move(m_pending.front());
            m_pending.pop_front();
        }
        handle(command);
    }
}

void SocketRuntime::pollTick()
{
    NetTransport *transport = nullptr;
    NetState state = NetState::Idle;
    std::optional<NetMode> mode;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop) {
            return;
        }
        transport = m_transport.get();
        state = m_state;
        mode = m_mode;
    }
    if (transport == nullptr || !mode) {
        return;
    }
    if (state != NetState::Listening && state != NetState::Connected) {
        return;
    }
    if (*mode == NetMode::TcpServer) {
        // While clients are connected the listener keeps accepting more; each
        // accepted client gets its own socket owned by the transport.
        pollAccept(*transport);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            state = m_state;
        }
        if (state == NetState::Connected) {
            pollReceive(*transport);
        }
    } else if (state == NetState::Connected) {
        pollReceive(*transport);
    }
}

void SocketRuntime::handle(const Command &command)
{
    switch (command.kind) {
    case Command::Kind::Open:
        handleOpen(command);
        break;
    case Command::Kind::Disconnect:
        handleDisconnect();
        break;
    case Command::Kind::Send:
        handleSend(command.data);
        break;
    }
}

void SocketRuntime::handleOpen(const Command &command)
{
    // Publish Connecting before a dial that may block for the connect timeout:
    // the badge must say "connecting", not keep the old state.
    publish();

    const NetMode mode = command.mode;
    if (!command.endpoint) {
        failOpen(messages::endpointRequired());
        return;
    }
    const Endpoint endpoint = *command.endpoint;

    std::unique_ptr<NetTransport> transport;
    try {
        transport = m_transportFactory();
        if (!transport) {
            throw SocketToolError("transport factory returned null");
        }
        transport->open(mode, endpoint);
    } catch (const TransportError &error) {
        if (transport) {
            try {
                transport->close();
            } catch (...) {
            }
        }
        failOpen(messages::openFailed(mode, endpoint, error.detail()));
        return;
    } catch (const std::exception &error) {
        if (transport) {
            try {
                transport->close();
            } catch (...) {
            }
        }
        failOpen(messages::openFailed(mode, endpoint, QString::fromUtf8(error.what())));
        return;
    }

    const std::optional<QString> peer =
        netModeIsServer(mode) ? std::nullopt : std::optional<QString>(endpoint.toString());
    const int clients = transport->clientCount();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_transport = std::move(transport);
        m_state = netModeIsServer(mode) ? NetState::Listening : NetState::Connected;
        m_peer = peer;
        m_error.reset();
        m_clients = clients;
    }

    if (mode == NetMode::TcpClient) {
        publish(notice(messages::connected(endpoint)));
    } else if (mode == NetMode::TcpServer) {
        publish(notice(messages::listening(endpoint)));
    } else {
        publish(notice(messages::bound(endpoint)));
    }
}

void SocketRuntime::handleDisconnect()
{
    bool wasActive = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        wasActive = m_state != NetState::Idle;
    }
    closeTransport();
    if (!wasActive) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = NetState::Idle;
        m_peer.reset();
        m_error.reset();
        m_clients = 0;
    }
    publish(notice(messages::disconnected()));
}

void SocketRuntime::handleSend(const QByteArray &data)
{
    NetTransport *transport = nullptr;
    bool connected = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        transport = m_transport.get();
        connected = m_state == NetState::Connected;
    }
    if (transport == nullptr || !connected) {
        return; // the connection went away between the request and this command
    }

    qint64 sent = 0;
    try {
        sent = transport->send(data);
    } catch (const TransportError &error) {
        failConnection(messages::sendFailed(error.detail()));
        return;
    } catch (const std::exception &error) {
        failConnection(messages::sendFailed(QString::fromUtf8(error.what())));
        return;
    }

    const qint64 written = std::max<qint64>(0, std::min<qint64>(sent, data.size()));
    const QByteArray payload = written < data.size() ? data.left(written) : data;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_txBytes += static_cast<quint64>(written);
    }
    publish(NetMessage(Direction::Tx, nowNs(), payload));
}

void SocketRuntime::pollAccept(NetTransport &transport)
{
    std::optional<QString> peer;
    try {
        peer = transport.accept(m_pollIntervalSeconds);
    } catch (const TransportError &error) {
        failConnection(messages::acceptFailed(error.detail()));
        return;
    } catch (const std::exception &error) {
        failConnection(messages::acceptFailed(QString::fromUtf8(error.what())));
        return;
    }
    if (!peer) {
        return;
    }
    const int clients = transport.clientCount();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = NetState::Connected;
        m_peer = peer;
        m_error.reset();
        m_clients = clients;
    }
    publish(notice(messages::peerConnected(*peer)));
}

void SocketRuntime::pollReceive(NetTransport &transport)
{
    std::optional<ReceiveResult> result;
    try {
        result = transport.receive(m_pollIntervalSeconds);
    } catch (const TransportError &error) {
        if (error.kind() == TransportErrorKind::PeerClosed) {
            peerClosed();
        } else {
            failConnection(messages::receiveFailed(error.detail()));
        }
        return;
    } catch (const std::exception &error) {
        failConnection(messages::receiveFailed(QString::fromUtf8(error.what())));
        return;
    }
    if (!result) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_rxBytes += static_cast<quint64>(result->data.size());
        if (result->peer) {
            m_peer = result->peer;
        }
        m_clients = transport.clientCount();
    }
    publish(NetMessage(Direction::Rx, nowNs(), result->data));
}

void SocketRuntime::peerClosed()
{
    std::optional<NetMode> mode;
    std::optional<QString> peer;
    int remaining = 0;
    std::optional<QString> activePeer;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        mode = m_mode;
        peer = m_peer;
        if (m_transport) {
            remaining = m_transport->clientCount();
            activePeer = m_transport->peer();
        }
    }
    if (mode == NetMode::TcpServer) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_clients = remaining;
            if (remaining > 0) {
                // Other accepted clients stay connected; the listening socket
                // never went away.
                m_state = NetState::Connected;
                m_peer = activePeer;
                m_error.reset();
            } else {
                m_state = NetState::Listening;
                m_peer.reset();
                m_error.reset();
            }
        }
        const QString who = peer.value_or(QStringLiteral("客户端"));
        if (remaining > 0) {
            publish(notice(messages::peerLeftWithRemaining(who, remaining)));
        } else {
            publish(notice(messages::peerLeft(who)));
        }
        return;
    }

    closeTransport();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = NetState::Idle;
        m_peer.reset();
        m_error.reset();
        m_clients = 0;
    }
    publish(notice(messages::closedByPeer(peer.value_or(QStringLiteral("对端")))));
}

void SocketRuntime::failOpen(const QString &sentence)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = NetState::Idle;
        m_peer.reset();
        m_error = sentence;
        m_clients = 0;
    }
    publish(notice(sentence));
}

void SocketRuntime::failConnection(const QString &sentence)
{
    closeTransport();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = NetState::Idle;
        m_peer.reset();
        m_error = sentence;
        m_clients = 0;
    }
    publish(notice(sentence));
}

void SocketRuntime::closeTransport()
{
    std::unique_ptr<NetTransport> transport;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        transport = std::move(m_transport);
    }
    if (!transport) {
        return;
    }
    try {
        transport->close();
    } catch (...) {
        // Closing must always finish.
    }
}

void SocketRuntime::shutdownWorker()
{
    closeTransport();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = NetState::Idle;
        m_peer.reset();
        m_clients = 0;
    }
    // Last honest snapshot (the socket is closed); the service drops the
    // listeners right after the stop.
    publish();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_finished = true;
    }
    m_finishedCv.notify_all();
}

NetMessage SocketRuntime::notice(const QString &text) const
{
    return NetMessage::system(text, nowNs());
}

void SocketRuntime::publish(const std::optional<NetMessage> &message)
{
    std::vector<NetListener *> listeners;
    NetSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_revision;
        snapshot.revision = m_revision;
        snapshot.state = m_state;
        snapshot.mode = m_mode;
        snapshot.endpoint = m_endpoint;
        snapshot.peer = m_peer;
        snapshot.error = m_error;
        snapshot.rxBytes = m_rxBytes;
        snapshot.txBytes = m_txBytes;
        snapshot.clients = m_clients;
        m_snapshot = snapshot;
        listeners = m_listeners;
    }

    if (message) {
        for (NetListener *listener : listeners) {
            try {
                listener->onMessage(*message);
            } catch (...) {
                // One bad listener must not stop the worker.
            }
        }
    }
    for (NetListener *listener : listeners) {
        try {
            listener->onSnapshot(snapshot);
        } catch (...) {
            // One bad listener must not stop the worker.
        }
    }
}

} // namespace egt::socket
