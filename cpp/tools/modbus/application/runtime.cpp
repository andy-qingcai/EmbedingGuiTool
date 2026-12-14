#include "tools/modbus/application/runtime.h"

#include "tools/modbus/application/messages.h"
#include "tools/modbus/domain/errors.h"

#include <QDateTime>
#include <QMetaObject>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace egt::modbus {
namespace {

qint64 nowNs()
{
    return QDateTime::currentMSecsSinceEpoch() * 1'000'000;
}

ModbusLogLevel levelFor(ModbusLogLevel level)
{
    return level;
}

} // namespace

/// Lives on the modbus worker thread. Owns the poll timer; every method below
/// runs on that thread through queued invocations from the runtime.
class ModbusWorker final : public QObject {
public:
    ModbusWorker(ModbusRuntime *runtime, int pollIntervalMs)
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
    ModbusRuntime *m_runtime = nullptr;
    QTimer *m_timer = nullptr;
    int m_pollIntervalMs = 10;
};

ModbusRuntime::ModbusRuntime(ModbusTransportFactory transportFactory, int commandCapacity,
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
    m_thread.setObjectName(QStringLiteral("modbus-worker"));
    m_worker = new ModbusWorker(this, intervalMs);
    m_worker->moveToThread(&m_thread);
    m_thread.start();
    QMetaObject::invokeMethod(
        m_worker, [worker = m_worker]() { worker->start(); }, Qt::QueuedConnection);
}

ModbusRuntime::~ModbusRuntime()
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

void ModbusRuntime::requestConnect(const ModbusConnectionConfig &config)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_state != ModbusLinkState::Idle) {
            throw ModbusValidationError(messages::alreadyActive().toStdString());
        }
        if (static_cast<int>(m_pendingCommands.size()) >= m_commandCapacity) {
            throw ModbusError(messages::queueFull(m_commandCapacity).toStdString());
        }
        m_state = ModbusLinkState::Connecting;
        m_config = config;
        m_error.reset();
        m_lastRequest.reset();
        m_lastResponse.reset();
        m_lastTxFrame.clear();
        m_lastRxFrame.clear();
        m_busy = false;
        m_pending = false;
        Command command;
        command.kind = Command::Kind::Connect;
        command.config = config;
        m_pendingCommands.push_back(std::move(command));
    }
    m_commandCv.notify_all();
    kick();
}

void ModbusRuntime::requestDisconnect()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_state == ModbusLinkState::Idle) {
            return;
        }
        if (static_cast<int>(m_pendingCommands.size()) >= m_commandCapacity) {
            throw ModbusError(messages::queueFull(m_commandCapacity).toStdString());
        }
        Command command;
        command.kind = Command::Kind::Disconnect;
        m_pendingCommands.push_back(std::move(command));
    }
    m_commandCv.notify_all();
    kick();
}

void ModbusRuntime::requestSubmit(const ModbusRequest &request)
{
    request.validate();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_state != ModbusLinkState::Connected) {
            throw ModbusError(messages::notConnected().toStdString());
        }
        if (m_busy) {
            throw ModbusError(messages::busy().toStdString());
        }
        if (static_cast<int>(m_pendingCommands.size()) >= m_commandCapacity) {
            throw ModbusError(messages::queueFull(m_commandCapacity).toStdString());
        }
        m_busy = true;
        Command command;
        command.kind = Command::Kind::Submit;
        command.request = request;
        m_pendingCommands.push_back(std::move(command));
    }
    m_commandCv.notify_all();
    kick();
}

ModbusSnapshot ModbusRuntime::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

Unsubscribe ModbusRuntime::addListener(ModbusListener *listener)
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

void ModbusRuntime::dropListeners()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.clear();
}

bool ModbusRuntime::stop(double timeoutSeconds)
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
    if (m_thread.isRunning()) {
        m_thread.wait();
    }
    return ended;
}

void ModbusRuntime::kick()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop || m_worker == nullptr) {
            return;
        }
    }
    QMetaObject::invokeMethod(
        m_worker, [worker = m_worker]() { worker->wake(); }, Qt::QueuedConnection);
}

// ---- worker loop -------------------------------------------------------------------

void ModbusRuntime::drainCommands()
{
    for (;;) {
        Command command;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stop || m_pendingCommands.empty()) {
                return;
            }
            command = std::move(m_pendingCommands.front());
            m_pendingCommands.pop_front();
        }
        handle(command);
    }
}

void ModbusRuntime::pollTick()
{
    ModbusTransport *transport = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop || m_state != ModbusLinkState::Connected || !m_transport) {
            return;
        }
        transport = m_transport.get();
    }

    std::optional<QByteArray> data;
    try {
        data = transport->receive(m_pollIntervalSeconds);
    } catch (const ModbusTransportError &error) {
        if (error.kind() == TransportErrorKind::PeerClosed) {
            failConnection(messages::peerClosed());
        } else {
            failConnection(messages::receiveFailed(error.detail()));
        }
        return;
    } catch (const std::exception &error) {
        failConnection(messages::receiveFailed(QString::fromUtf8(error.what())));
        return;
    }

    if (data && !data->isEmpty()) {
        handleIncoming(*data);
    }
    noteParserNoise();
    checkTimeout();
}

void ModbusRuntime::handle(const Command &command)
{
    switch (command.kind) {
    case Command::Kind::Connect:
        handleConnect(command.config);
        break;
    case Command::Kind::Disconnect:
        handleDisconnect();
        break;
    case Command::Kind::Submit:
        handleSubmit(command.request);
        break;
    }
}

void ModbusRuntime::handleConnect(const ModbusConnectionConfig &config)
{
    // Publish Connecting before a dial that may block: the badge must not keep
    // showing a stale state.
    publishLog(ModbusLogLevel::Info,
               QStringLiteral("正在连接 %1").arg(messages::configLabel(config)));

    std::unique_ptr<ModbusTransport> transport;
    try {
        transport = m_transportFactory(config);
        if (!transport) {
            throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                       QStringLiteral("transport factory returned null"));
        }
        transport->open(config);
    } catch (const ModbusTransportError &error) {
        if (transport) {
            try {
                transport->close();
            } catch (...) {
            }
        }
        failOpen(messages::openFailed(config, error.detail()));
        return;
    } catch (const std::exception &error) {
        if (transport) {
            try {
                transport->close();
            } catch (...) {
            }
        }
        failOpen(messages::openFailed(config, QString::fromUtf8(error.what())));
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_transport = std::move(transport);
        m_state = ModbusLinkState::Connected;
        m_config = config;
        m_error.reset();
        m_nextTransactionId = 0;
        m_pendingTransactionId = 0;
        m_lastTransactionId = 0;
        m_busy = false;
        m_pending = false;
        m_rtuInvalidSeen = 0;
    }
    m_mbapParser.reset();
    m_rtuParser.reset();
    publishLog(ModbusLogLevel::Info, messages::connected(config));
}

void ModbusRuntime::handleDisconnect()
{
    closeTransport();
    m_mbapParser.reset();
    m_rtuParser.reset();
    m_rtuInvalidSeen = 0;

    bool wasActive = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        wasActive = m_state != ModbusLinkState::Idle;
        m_state = ModbusLinkState::Idle;
        m_busy = false;
        m_pending = false;
        m_error.reset();
    }
    if (!wasActive) {
        return;
    }
    publishLog(ModbusLogLevel::Info, messages::disconnected());
}

void ModbusRuntime::handleSubmit(const ModbusRequest &request)
{
    ModbusTransport *transport = nullptr;
    ModbusConnectionConfig config;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != ModbusLinkState::Connected || !m_transport) {
            // A disconnect won the race after the request was queued.
            m_busy = false;
            m_pending = false;
            transport = nullptr;
        } else {
            transport = m_transport.get();
            if (m_config) {
                config = *m_config;
            }
        }
    }
    if (transport == nullptr) {
        publish();
        return;
    }

    quint16 transactionId = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_nextTransactionId;
        if (m_nextTransactionId == 0) {
            m_nextTransactionId = 1;
        }
        transactionId = m_nextTransactionId;
    }

    QByteArray frame;
    try {
        const QByteArray pdu = request.encodePdu();
        frame = config.mode == ModbusMode::Tcp
                    ? buildMbapFrame(transactionId, request.unitId, pdu)
                    : buildRtuRequest(request);
    } catch (const std::exception &error) {
        failPendingProtocol(messages::protocolError(QString::fromUtf8(error.what())));
        return;
    }

    m_mbapParser.reset();
    m_rtuParser.reset();
    m_rtuInvalidSeen = 0;

    try {
        transport->send(frame);
    } catch (const ModbusTransportError &error) {
        failConnection(messages::sendFailed(error.detail()));
        return;
    } catch (const std::exception &error) {
        failConnection(messages::sendFailed(QString::fromUtf8(error.what())));
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_requests;
        m_txBytes += static_cast<quint64>(frame.size());
        m_lastRequest = request;
        m_lastTxFrame = frame;
        m_lastRxFrame.clear();
        m_lastResponse.reset();
        m_lastTransactionId = transactionId;
        m_pendingTransactionId = transactionId;
        m_pending = true;
        m_busy = true;
        m_pendingSince = std::chrono::steady_clock::now();
        m_error.reset();
    }
    publishLog(ModbusLogLevel::Info,
               messages::requestSent(request, static_cast<int>(frame.size()), transactionId));
}

void ModbusRuntime::handleIncoming(const QByteArray &bytes)
{
    ModbusMode mode = ModbusMode::Tcp;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_rxBytes += static_cast<quint64>(bytes.size());
        if (m_config) {
            mode = m_config->mode;
        }
    }

    if (mode == ModbusMode::Tcp) {
        m_mbapParser.append(bytes);
        for (;;) {
            std::optional<MbapFrame> frame;
            try {
                frame = m_mbapParser.next();
            } catch (const ModbusProtocolError &error) {
                failPendingProtocol(messages::protocolError(QString::fromUtf8(error.what())));
                m_mbapParser.reset();
                return;
            }
            if (!frame) {
                return;
            }

            bool pending = false;
            ModbusRequest request;
            quint16 expectedTransaction = 0;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                pending = m_pending && m_lastRequest.has_value();
                if (pending) {
                    request = *m_lastRequest;
                    expectedTransaction = m_pendingTransactionId;
                }
            }
            if (!pending) {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    ++m_protocolErrors;
                }
                publishLog(ModbusLogLevel::Warning,
                           messages::strayResponse(frame->transactionId));
                continue;
            }
            if (frame->transactionId != expectedTransaction) {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    ++m_protocolErrors;
                }
                publishLog(ModbusLogLevel::Warning,
                           messages::transactionMismatch(expectedTransaction,
                                                         frame->transactionId));
                continue;
            }
            if (frame->unitId != request.unitId) {
                failPendingProtocol(
                    QStringLiteral("响应单元 ID %1 与请求 %2 不一致")
                        .arg(frame->unitId)
                        .arg(request.unitId));
                continue;
            }
            try {
                const ModbusResponse response = parseResponse(request, frame->pdu);
                completeResponse(response, frame->rawFrame, frame->transactionId);
            } catch (const ModbusProtocolError &error) {
                failPendingProtocol(messages::protocolError(QString::fromUtf8(error.what())));
            }
        }
    }

    m_rtuParser.append(bytes);
    for (;;) {
        const std::optional<QByteArray> frame = m_rtuParser.nextFrame();
        if (!frame) {
            return;
        }
        bool pending = false;
        ModbusRequest request;
        quint16 transactionId = 0;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            pending = m_pending && m_lastRequest.has_value();
            if (pending) {
                request = *m_lastRequest;
                transactionId = m_pendingTransactionId;
            }
        }
        if (!pending) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_protocolErrors;
            }
            publishLog(ModbusLogLevel::Warning, QStringLiteral("忽略了没有在途请求的 RTU 响应"));
            continue;
        }
        try {
            const ModbusResponse response = parseRtuResponse(*frame, request);
            completeResponse(response, *frame, transactionId);
        } catch (const ModbusProtocolError &error) {
            failPendingProtocol(messages::protocolError(QString::fromUtf8(error.what())));
        }
    }
}

void ModbusRuntime::checkTimeout()
{
    bool expired = false;
    ModbusRequest request;
    int timeoutMs = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_pending || !m_lastRequest || !m_config) {
            return;
        }
        timeoutMs = m_config->timeoutMs;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_pendingSince);
        if (elapsed.count() < timeoutMs) {
            return;
        }
        m_pending = false;
        m_busy = false;
        ++m_timeouts;
        request = *m_lastRequest;
        m_error = messages::timeout(request, timeoutMs);
        expired = true;
    }
    if (!expired) {
        return;
    }
    publishLog(ModbusLogLevel::Error, messages::timeout(request, timeoutMs));
}

void ModbusRuntime::completeResponse(const ModbusResponse &response, const QByteArray &rawFrame,
                                     quint16 transactionId)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_responses;
        if (response.exception) {
            ++m_exceptions;
        }
        m_lastResponse = response;
        m_lastRxFrame = rawFrame;
        m_lastTransactionId = transactionId;
        m_pending = false;
        m_busy = false;
        m_error.reset();
    }
    if (response.exception) {
        publishLog(ModbusLogLevel::Warning, messages::exceptionReceived(response));
    } else {
        publishLog(ModbusLogLevel::Info, messages::responseReceived(response));
    }
}

void ModbusRuntime::failPendingProtocol(const QString &detail)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_protocolErrors;
        m_pending = false;
        m_busy = false;
        m_error = detail;
    }
    publishLog(ModbusLogLevel::Error, detail);
}

void ModbusRuntime::failOpen(const QString &detail)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = ModbusLinkState::Idle;
        m_busy = false;
        m_pending = false;
        m_error = detail;
    }
    publishLog(ModbusLogLevel::Error, detail);
}

void ModbusRuntime::failConnection(const QString &detail)
{
    closeTransport();
    m_mbapParser.reset();
    m_rtuParser.reset();
    m_rtuInvalidSeen = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = ModbusLinkState::Idle;
        m_busy = false;
        m_pending = false;
        m_error = detail;
    }
    publishLog(ModbusLogLevel::Error, detail);
}

void ModbusRuntime::closeTransport()
{
    std::unique_ptr<ModbusTransport> transport;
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

void ModbusRuntime::noteParserNoise()
{
    ModbusMode mode = ModbusMode::Tcp;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_config) {
            mode = m_config->mode;
        }
    }
    if (mode != ModbusMode::Rtu) {
        return;
    }
    const quint64 invalid = m_rtuParser.invalidFrames();
    if (invalid <= m_rtuInvalidSeen) {
        return;
    }
    const quint64 dropped = invalid - m_rtuInvalidSeen;
    m_rtuInvalidSeen = invalid;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_protocolErrors += dropped;
    }
    publishLog(ModbusLogLevel::Warning, messages::invalidFrames(dropped));
}

void ModbusRuntime::shutdownWorker()
{
    closeTransport();
    m_mbapParser.reset();
    m_rtuParser.reset();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = ModbusLinkState::Idle;
        m_busy = false;
        m_pending = false;
    }
    publish();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_finished = true;
    }
    m_finishedCv.notify_all();
}

ModbusSnapshot ModbusRuntime::snapshotLocked() const
{
    ModbusSnapshot snapshot;
    snapshot.revision = m_revision;
    snapshot.state = m_state;
    snapshot.config = m_config;
    snapshot.error = m_error;
    snapshot.lastRequest = m_lastRequest;
    snapshot.lastResponse = m_lastResponse;
    snapshot.lastTxFrame = m_lastTxFrame;
    snapshot.lastRxFrame = m_lastRxFrame;
    snapshot.requests = m_requests;
    snapshot.responses = m_responses;
    snapshot.exceptions = m_exceptions;
    snapshot.timeouts = m_timeouts;
    snapshot.protocolErrors = m_protocolErrors;
    snapshot.txBytes = m_txBytes;
    snapshot.rxBytes = m_rxBytes;
    snapshot.lastTransactionId = m_lastTransactionId;
    snapshot.busy = m_busy;
    return snapshot;
}

void ModbusRuntime::publish(const std::optional<ModbusLogEvent> &log)
{
    std::vector<ModbusListener *> listeners;
    ModbusSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_revision;
        m_snapshot = snapshotLocked();
        snapshot = m_snapshot;
        listeners = m_listeners;
    }
    for (ModbusListener *listener : listeners) {
        listener->onSnapshot(snapshot);
    }
    if (log) {
        for (ModbusListener *listener : listeners) {
            listener->onLog(*log);
        }
    }
}

void ModbusRuntime::publishLog(ModbusLogLevel level, const QString &text)
{
    ModbusLogEvent event;
    event.timestampNs = nowNs();
    event.level = levelFor(level);
    event.text = text;
    publish(event);
}

} // namespace egt::modbus
