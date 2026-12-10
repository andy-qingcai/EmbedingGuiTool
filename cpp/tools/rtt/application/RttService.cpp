#include "application/RttService.h"

#include "application/RttMessages.h"
#include "domain/Ring.h"
#include "domain/RttError.h"

#include <QDebug>
#include <QString>

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace egt::rtt {

namespace {

qint64 steadyNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

qint64 systemNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

QString exceptionText(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

/// Adapts the session port to the two memory ports the domain consumes.
class SessionMemory final : public MemoryReader, public MemoryWriter {
public:
    explicit SessionMemory(RttSessionPort &port) : m_port(port) {}

    QByteArray readMemory(quint64 address, int length) const override
    {
        return m_port.readMemory(address, length);
    }

    void writeMemory(quint64 address, const QByteArray &data) override
    {
        m_port.writeMemory(address, data);
    }

private:
    RttSessionPort &m_port;
};

} // namespace

RttService::RttService(std::unique_ptr<RttSessionFactory> factory,
                       int pollIntervalMs,
                       int statsIntervalMs,
                       int maxScanBytes,
                       int readChunkBytes)
    : m_factory(std::move(factory)),
      m_pollIntervalMs(pollIntervalMs),
      m_statsIntervalMs(statsIntervalMs),
      m_maxScanBytes(maxScanBytes),
      m_readChunkBytes(readChunkBytes)
{
    if (!m_factory) {
        throw std::invalid_argument("factory must not be null");
    }
    if (m_pollIntervalMs <= 0) {
        throw std::invalid_argument("pollIntervalMs must be > 0");
    }
    if (m_statsIntervalMs <= 0) {
        throw std::invalid_argument("statsIntervalMs must be > 0");
    }
    if (m_maxScanBytes < 1) {
        throw std::invalid_argument("maxScanBytes must be >= 1");
    }
    if (m_readChunkBytes < 1) {
        throw std::invalid_argument("readChunkBytes must be >= 1");
    }
    m_pollIntervalNs = static_cast<qint64>(m_pollIntervalMs) * 1000000;
    m_statsIntervalNs = static_cast<qint64>(m_statsIntervalMs) * 1000000;
    m_alive = std::make_shared<bool>(true);
    m_snapshot.host = m_host;
    m_snapshot.port = m_port;
    m_worker = std::thread(&RttService::run, this);
}

RttService::~RttService()
{
    shutdown();
    if (m_worker.joinable()) {
        if (!onWorkerThread()) {
            m_worker.join();
        } else {
            // Destructing the service from its own worker is a caller defect
            // that cannot be joined; detach only so the process does not abort.
            m_worker.detach();
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_alive) {
        *m_alive = false;
    }
}

bool RttService::onWorkerThread() const
{
    return m_worker.joinable() && std::this_thread::get_id() == m_worker.get_id();
}

RttService::PostResult RttService::post(Command command)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shutDown && command.kind != Command::Kind::StopWorker) {
        return PostResult::Shutdown;
    }
    if (m_commands.size() >= static_cast<size_t>(MaxCommands)
        && command.kind != Command::Kind::StopWorker) {
        return PostResult::Full;
    }
    m_commands.push_back(std::move(command));
    m_commandReady.notify_one();
    return PostResult::Accepted;
}

void RttService::postStop()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    // A stop must always be accepted; anything still queued is refused work.
    // Whoever waits on a queued disconnect must not hang: answer it now.
    for (const Command &command : m_commands) {
        if (command.disconnectSignal) {
            std::lock_guard<std::mutex> signalLock(command.disconnectSignal->mutex);
            command.disconnectSignal->done = true;
            command.disconnectSignal->cv.notify_all();
        }
    }
    m_commands.clear();
    m_commands.push_back(Command{Command::Kind::StopWorker, {}, 0, 0, 0, 0, {}, nullptr});
    m_commandReady.notify_all();
}

bool RttService::waitFinished(int timeoutMs)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_finishedCv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                 [this]() { return m_finished; });
}

void RttService::joinWorker()
{
    if (m_worker.joinable() && !onWorkerThread()) {
        m_worker.join();
    }
}

// ---- facade: connection ---------------------------------------------------------

RttRequestResult RttService::connect(const QString &host, int port)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                             messages::serviceClosed());
        }
    }
    const QString canonical = host.trimmed();
    if (canonical.isEmpty()) {
        return RttRequestResult::failure(RttRequestResult::Status::InvalidArgument,
                                         QStringLiteral("GDB Server 地址不能为空"));
    }
    if (port < 1 || port > 65535) {
        return RttRequestResult::failure(
            RttRequestResult::Status::InvalidArgument,
            QStringLiteral("GDB Server 端口必须是 1..65535 的整数，收到 %1").arg(port));
    }
    Command command;
    command.kind = Command::Kind::Connect;
    command.host = canonical;
    command.port = port;
    switch (post(std::move(command))) {
    case PostResult::Accepted:
        return RttRequestResult::success();
    case PostResult::Full:
        return RttRequestResult::failure(messages::commandQueueFull());
    case PostResult::Shutdown:
        break;
    }
    return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                     messages::serviceClosed());
}

RttRequestResult RttService::disconnect()
{
    bool workerGone = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                             messages::serviceClosed());
        }
        workerGone = m_finished;
    }
    if (workerGone || onWorkerThread()) {
        // No thread can answer (or a listener asked from inside the worker):
        // the close has to happen inline.
        disconnectNow();
        return RttRequestResult::success();
    }
    auto signal = std::make_shared<DisconnectSignal>();
    Command command;
    command.kind = Command::Kind::Disconnect;
    command.disconnectSignal = signal;
    switch (post(std::move(command))) {
    case PostResult::Accepted:
        break;
    case PostResult::Full:
        return RttRequestResult::failure(messages::commandQueueFull());
    case PostResult::Shutdown:
        return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                         messages::serviceClosed());
    }
    std::unique_lock<std::mutex> lock(signal->mutex);
    if (!signal->cv.wait_for(lock, std::chrono::milliseconds(3000),
                             [&signal]() { return signal->done; })) {
        return RttRequestResult::failure(messages::disconnectBusy(3.0));
    }
    return RttRequestResult::success();
}

// ---- facade: control block ------------------------------------------------------

RttRequestResult RttService::scan(quint64 start, int size)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                             messages::serviceClosed());
        }
    }
    if (size < 1 || size > m_maxScanBytes) {
        return RttRequestResult::failure(
            RttRequestResult::Status::InvalidArgument,
            QStringLiteral("扫描大小必须是 1..%1 字节的整数，收到 %2")
                .arg(m_maxScanBytes)
                .arg(size));
    }
    if (start > 0xFFFFFFFFFFFFFFFFULL - static_cast<quint64>(size)) {
        return RttRequestResult::failure(RttRequestResult::Status::InvalidArgument,
                                         QStringLiteral("扫描范围越过 64 位地址空间"));
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_connected) {
            return RttRequestResult::failure(RttRequestResult::Status::NotConnected,
                                             messages::notConnected());
        }
    }
    Command command;
    command.kind = Command::Kind::Scan;
    command.start = start;
    command.size = size;
    switch (post(std::move(command))) {
    case PostResult::Accepted:
        return RttRequestResult::success();
    case PostResult::Full:
        return RttRequestResult::failure(messages::commandQueueFull());
    case PostResult::Shutdown:
        break;
    }
    return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                     messages::serviceClosed());
}

RttRequestResult RttService::startStreaming()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                             messages::serviceClosed());
        }
        if (!m_connected) {
            return RttRequestResult::failure(RttRequestResult::Status::NotConnected,
                                             messages::notConnected());
        }
        if (!m_controlBlock) {
            return RttRequestResult::failure(RttRequestResult::Status::NotScanned,
                                             messages::notScanned());
        }
    }
    Command command;
    command.kind = Command::Kind::Start;
    switch (post(std::move(command))) {
    case PostResult::Accepted:
        return RttRequestResult::success();
    case PostResult::Full:
        return RttRequestResult::failure(messages::commandQueueFull());
    case PostResult::Shutdown:
        break;
    }
    return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                     messages::serviceClosed());
}

RttRequestResult RttService::stopStreaming()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                             messages::serviceClosed());
        }
    }
    Command command;
    command.kind = Command::Kind::Stop;
    switch (post(std::move(command))) {
    case PostResult::Accepted:
        return RttRequestResult::success();
    case PostResult::Full:
        return RttRequestResult::failure(messages::commandQueueFull());
    case PostResult::Shutdown:
        break;
    }
    return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                     messages::serviceClosed());
}

// ---- facade: down buffer --------------------------------------------------------

RttRequestResult RttService::write(int channel, const QByteArray &data)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                             messages::serviceClosed());
        }
    }
    if (channel < 0) {
        return RttRequestResult::failure(
            RttRequestResult::Status::InvalidArgument,
            QStringLiteral("通道号必须是非负整数，收到 %1").arg(channel));
    }
    if (data.isEmpty()) {
        return RttRequestResult::failure(RttRequestResult::Status::InvalidArgument,
                                         QStringLiteral("发送内容不能为空"));
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_connected) {
            return RttRequestResult::failure(RttRequestResult::Status::NotConnected,
                                             messages::notConnected());
        }
        if (!m_controlBlock) {
            return RttRequestResult::failure(RttRequestResult::Status::NotScanned,
                                             messages::notScanned());
        }
        if (m_controlBlock->downChannel(channel) == nullptr) {
            return RttRequestResult::failure(RttRequestResult::Status::NoChannel,
                                             messages::noDownChannel(channel));
        }
    }
    Command command;
    command.kind = Command::Kind::Write;
    command.channel = channel;
    command.data = data;
    switch (post(std::move(command))) {
    case PostResult::Accepted:
        return RttRequestResult::success();
    case PostResult::Full:
        return RttRequestResult::failure(messages::commandQueueFull());
    case PostResult::Shutdown:
        break;
    }
    return RttRequestResult::failure(RttRequestResult::Status::Shutdown,
                                     messages::serviceClosed());
}

// ---- facade: observation --------------------------------------------------------

RttSnapshot RttService::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

RttUnsubscribe RttService::subscribe(RttListener *listener)
{
    if (listener == nullptr) {
        return []() {};
    }
    std::shared_ptr<bool> alive = m_alive;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return []() {};
        }
        m_listeners.append(listener);
    }
    return [this, listener, alive]() {
        if (!alive || !*alive) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        m_listeners.removeAll(listener);
    };
}

void RttService::shutdown(int timeoutMs)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return;
        }
        m_shutDown = true;
    }
    if (onWorkerThread()) {
        // A listener asked for the shutdown: the sentinel ends the loop once
        // this callback returns; joining ourselves is impossible.
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_streaming = false;
        }
        postStop();
        closeSession();
        resetAfterStop();
        return;
    }
    postStop();
    if (waitFinished(timeoutMs)) {
        joinWorker();
        resetAfterStop();
        return;
    }
    // The worker may be inside a socket read; closing from here is the only
    // way to make it wind down. Nothing else uses the session from now on.
    qWarning("rtt: %s", messages::workerBusy(timeoutMs / 1000.0).toUtf8().constData());
    closeSession();
    waitFinished(300);
    joinWorker();
    resetAfterStop();
}

// ---- guards ---------------------------------------------------------------------

bool RttService::streaming() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_streaming;
}

void RttService::closeSession()
{
    std::shared_ptr<RttSessionPort> session;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        session = std::move(m_session);
        m_session.reset();
    }
    if (!session) {
        return;
    }
    try {
        session->close();
    } catch (...) {
        qWarning("rtt: closing the GDB session failed");
    }
}

void RttService::resetAfterStop()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_session.reset();
    m_controlBlock.reset();
    m_streaming = false;
    m_connected = false;
    m_state = RttState::Disconnected;
    m_hasError = false;
    m_error.clear();
    ++m_revision;
    m_snapshot = snapshotLocked();
    m_listeners.clear();
}

// ---- worker ---------------------------------------------------------------------

void RttService::run()
{
    try {
        for (;;) {
            Command command;
            bool hasCommand = false;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                const int waitMs = m_streaming ? m_pollIntervalMs : 500;
                m_commandReady.wait_for(lock, std::chrono::milliseconds(waitMs),
                                        [this]() { return !m_commands.empty(); });
                if (!m_commands.empty()) {
                    command = std::move(m_commands.front());
                    m_commands.pop_front();
                    hasCommand = true;
                }
            }
            if (hasCommand && command.kind == Command::Kind::StopWorker) {
                break;
            }
            if (hasCommand) {
                try {
                    execute(command);
                } catch (const std::exception &error) {
                    fail(messages::internalError(exceptionText(error)));
                } catch (...) {
                    fail(messages::internalError(QStringLiteral("未知错误")));
                }
            }
            if (streaming()) {
                pollIfDue();
            }
        }
    } catch (...) {
        // One command must not kill the worker; the loop above already maps
        // command failures to the snapshot.
    }
    closeSession();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_streaming = false;
        m_connected = false;
        if (m_state != RttState::Error) {
            m_state = RttState::Disconnected;
        }
        m_snapshot = snapshotLocked();
        m_finished = true;
    }
    m_finishedCv.notify_all();
}

void RttService::execute(const Command &command)
{
    switch (command.kind) {
    case Command::Kind::Connect:
        handleConnect(command.host, command.port);
        break;
    case Command::Kind::Disconnect:
        disconnectNow();
        if (command.disconnectSignal) {
            std::lock_guard<std::mutex> lock(command.disconnectSignal->mutex);
            command.disconnectSignal->done = true;
            command.disconnectSignal->cv.notify_all();
        }
        break;
    case Command::Kind::Scan:
        handleScan(command.start, command.size);
        break;
    case Command::Kind::Start:
        handleStart();
        break;
    case Command::Kind::Stop:
        handleStop();
        break;
    case Command::Kind::Write:
        handleWrite(command.channel, command.data);
        break;
    case Command::Kind::StopWorker:
        break;
    }
}

// ---- commands -------------------------------------------------------------------

void RttService::handleConnect(const QString &host, int port)
{
    closeSession();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_host = host;
        m_port = port;
        m_state = RttState::Connecting;
        m_connected = false;
        m_controlBlock.reset();
        m_streaming = false;
        m_rxBytes = m_txBytes = m_polls = 0;
        m_hasError = false;
        m_error.clear();
    }
    publish(false);
    log(QStringLiteral("info"), messages::connecting(host, port));

    std::unique_ptr<RttSessionPort> opened;
    try {
        opened = m_factory->open(host, static_cast<quint16>(port));
    } catch (const std::exception &error) {
        const QString message = messages::connectFailed(host, port, exceptionText(error));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_session.reset();
            m_connected = false;
            m_state = RttState::Error;
            m_hasError = true;
            m_error = message;
        }
        publish(false);
        log(QStringLiteral("error"), message);
        return;
    } catch (...) {
        const QString message =
            messages::connectFailed(host, port, QStringLiteral("未知错误"));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_session.reset();
            m_connected = false;
            m_state = RttState::Error;
            m_hasError = true;
            m_error = message;
        }
        publish(false);
        log(QStringLiteral("error"), message);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_session = std::move(opened);
        m_connected = true;
        m_state = RttState::Connected;
        m_controlBlock.reset();
        m_hasError = false;
        m_error.clear();
        m_lastPollNs = 0;
        m_lastStatsNs = 0;
        m_statsDirty = false;
    }
    publish(false);
    log(QStringLiteral("info"), messages::connected(host, port));
}

void RttService::disconnectNow()
{
    bool wasConnected = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        wasConnected = m_connected;
        m_streaming = false;
        m_connected = false;
        m_controlBlock.reset();
        m_state = RttState::Disconnected;
        m_hasError = false;
        m_error.clear();
    }
    closeSession();
    publish(false);
    if (wasConnected) {
        log(QStringLiteral("info"), messages::disconnected());
    }
}

void RttService::handleScan(quint64 start, int size)
{
    std::shared_ptr<RttSessionPort> session;
    bool missing = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        session = m_session;
        if (!session || !m_connected) {
            m_hasError = true;
            m_error = messages::notConnected();
            m_state = RttState::Error;
            missing = true;
        } else {
            m_streaming = false;
            m_controlBlock.reset();
            m_state = RttState::Scanning;
            m_hasError = false;
            m_error.clear();
        }
    }
    publish(false);
    if (missing) {
        return;
    }
    log(QStringLiteral("info"), messages::scanning(start, size));

    QByteArray memory;
    try {
        memory = session->readMemory(start, size);
    } catch (const std::exception &error) {
        const QString message = messages::scanReadFailed(start, size, exceptionText(error));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state = m_connected ? RttState::Connected : RttState::Error;
            m_hasError = true;
            m_error = message;
            m_controlBlock.reset();
            m_streaming = false;
        }
        publish(false);
        log(QStringLiteral("error"), message);
        return;
    }

    const std::optional<int> offset = findControlBlock(memory);
    if (!offset.has_value()) {
        const QString message = messages::scanSignatureMissing(start, size);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state = m_connected ? RttState::Connected : RttState::Error;
            m_hasError = true;
            m_error = message;
            m_controlBlock.reset();
            m_streaming = false;
        }
        publish(false);
        log(QStringLiteral("error"), message);
        return;
    }

    RttControlBlock block;
    try {
        block = detectControlBlock(memory.mid(*offset), start + static_cast<quint64>(*offset));
    } catch (const std::exception &error) {
        const QString message = messages::scanLayoutFailed(exceptionText(error));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state = m_connected ? RttState::Connected : RttState::Error;
            m_hasError = true;
            m_error = message;
            m_controlBlock.reset();
            m_streaming = false;
        }
        publish(false);
        log(QStringLiteral("error"), message);
        return;
    }

    // Read every name; a name that cannot be read leaves the channel unnamed.
    SessionMemory memoryPort(*session);
    for (RttChannel &channel : block.up) {
        try {
            channel.name = readChannelName(memoryPort, channel);
        } catch (const std::exception &error) {
            qWarning("rtt: reading the name of %s channel %d failed: %s",
                     qPrintable(channel.direction), channel.index, error.what());
            channel.name.clear();
        }
    }
    for (RttChannel &channel : block.down) {
        try {
            channel.name = readChannelName(memoryPort, channel);
        } catch (const std::exception &error) {
            qWarning("rtt: reading the name of %s channel %d failed: %s",
                     qPrintable(channel.direction), channel.index, error.what());
            channel.name.clear();
        }
    }

    const int upCount = block.up.size();
    const int downCount = block.down.size();
    const quint64 address = block.address;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_controlBlock = std::make_shared<RttControlBlock>(block);
        m_state = RttState::Connected;
        m_hasError = false;
        m_error.clear();
    }
    publish(false);
    log(QStringLiteral("info"), messages::scanFound(address, upCount, downCount));
}

void RttService::handleStart()
{
    int count = 0;
    bool refused = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_connected || !m_controlBlock) {
            m_hasError = true;
            m_error = messages::notConnected();
            m_state = m_connected ? RttState::Connected : RttState::Error;
            refused = true;
        } else {
            m_streaming = true;
            m_state = RttState::Streaming;
            m_hasError = false;
            m_error.clear();
            m_lastPollNs = 0;
            m_lastStatsNs = 0;
            m_statsDirty = false;
            count = m_controlBlock->up.size();
        }
    }
    publish(false);
    if (!refused) {
        log(QStringLiteral("info"), messages::streamingStarted(count));
    }
}

void RttService::handleStop()
{
    bool wasStreaming = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        wasStreaming = m_streaming;
        m_streaming = false;
        if (m_connected && m_state == RttState::Streaming) {
            m_state = RttState::Connected;
        }
    }
    publish(false);
    if (wasStreaming) {
        log(QStringLiteral("info"), messages::streamingStopped());
    }
}

void RttService::handleWrite(int channel, const QByteArray &data)
{
    std::shared_ptr<RttSessionPort> session;
    std::shared_ptr<RttControlBlock> controlBlock;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        session = m_session;
        controlBlock = m_controlBlock;
    }
    if (!session || !controlBlock) {
        fail(messages::notConnected());
        return;
    }
    const RttChannel *target = controlBlock->downChannel(channel);
    if (target == nullptr) {
        const QString message = messages::noDownChannel(channel);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_hasError = true;
            m_error = message;
        }
        publish(false);
        log(QStringLiteral("error"), message);
        return;
    }

    SessionMemory memory(*session);
    DownWrite result;
    try {
        result = writeDownBuffer(*target, memory, memory, data);
    } catch (const std::exception &error) {
        const QString message = messages::writeFailed(channel, exceptionText(error));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_hasError = true;
            m_error = message;
        }
        publish(false);
        log(QStringLiteral("error"), message);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_txBytes += static_cast<quint64>(result.written);
        if (result.truncated()) {
            m_hasError = true;
            m_error = messages::writePartial(channel, result.written, static_cast<int>(data.size()));
        } else {
            m_hasError = false;
            m_error.clear();
        }
    }
    publish(true);
    if (result.truncated()) {
        log(QStringLiteral("warning"), messages::writePartial(channel, result.written, static_cast<int>(data.size())));
    }
}

// ---- polling --------------------------------------------------------------------

void RttService::pollIfDue()
{
    const qint64 now = steadyNowNs();
    if (now - m_lastPollNs < m_pollIntervalNs) {
        return;
    }
    m_lastPollNs = now;
    pollOnce();
    maybePublishStats(now);
}

void RttService::pollOnce()
{
    std::shared_ptr<RttSessionPort> session;
    std::shared_ptr<RttControlBlock> controlBlock;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_streaming) {
            return;
        }
        session = m_session;
        controlBlock = m_controlBlock;
    }
    if (!session || !controlBlock) {
        return;
    }
    const qint64 timestampNs = systemNowNs();
    SessionMemory memory(*session);
    for (const RttChannel &channel : controlBlock->up) {
        UpRead read;
        try {
            read = readUpBuffer(channel, memory, m_readChunkBytes);
            if (!read.data.isEmpty()) {
                writeRdOff(channel, memory, read.rdOff);
            }
        } catch (const std::exception &error) {
            fail(messages::pollFailed(exceptionText(error)));
            return;
        }
        if (!read.data.isEmpty()) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_rxBytes += static_cast<quint64>(read.data.size());
                m_statsDirty = true;
            }
            emitData(RttDataEvent{channel.index, timestampNs, read.data});
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_polls;
        m_statsDirty = true;
    }
}

void RttService::maybePublishStats(qint64 nowMonotonicNs)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_statsDirty) {
            return;
        }
        if (nowMonotonicNs - m_lastStatsNs < m_statsIntervalNs) {
            return;
        }
        m_lastStatsNs = nowMonotonicNs;
        m_statsDirty = false;
    }
    publish(true);
}

void RttService::fail(const QString &message)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = RttState::Error;
        m_hasError = true;
        m_error = message;
        m_connected = false;
        m_streaming = false;
    }
    closeSession();
    publish(false);
    log(QStringLiteral("error"), message);
}

// ---- publishing -----------------------------------------------------------------

RttSnapshot RttService::snapshotLocked() const
{
    RttSnapshot snapshot;
    snapshot.revision = m_revision;
    snapshot.state = m_state;
    snapshot.host = m_host;
    snapshot.port = m_port;
    snapshot.connected = m_connected;
    if (m_controlBlock) {
        snapshot.hasControlBlock = true;
        snapshot.controlBlock = m_controlBlock->address;
        snapshot.pointerSize = m_controlBlock->pointerSize;
        for (const RttChannel &channel : m_controlBlock->up) {
            snapshot.upChannels.append(
                RttChannelInfo{channel.index, channel.direction, channel.name, channel.size});
        }
        for (const RttChannel &channel : m_controlBlock->down) {
            snapshot.downChannels.append(
                RttChannelInfo{channel.index, channel.direction, channel.name, channel.size});
        }
    }
    snapshot.streaming = m_streaming;
    snapshot.rxBytes = m_rxBytes;
    snapshot.txBytes = m_txBytes;
    snapshot.polls = m_polls;
    snapshot.hasError = m_hasError;
    snapshot.error = m_error;
    return snapshot;
}

QVector<RttListener *> RttService::listenersLocked() const
{
    return m_listeners;
}

RttSnapshot RttService::publish(bool stats)
{
    RttSnapshot snapshot;
    QVector<RttListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_revision;
        snapshot = snapshotLocked();
        m_snapshot = snapshot;
        listeners = listenersLocked();
    }
    for (RttListener *listener : listeners) {
        try {
            if (stats) {
                listener->onStats(snapshot);
            } else {
                listener->onSnapshot(snapshot);
            }
        } catch (...) {
            qWarning("rtt: listener %s failed", stats ? "onStats" : "onSnapshot");
        }
    }
    return snapshot;
}

void RttService::emitData(const RttDataEvent &event)
{
    QVector<RttListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        listeners = listenersLocked();
    }
    for (RttListener *listener : listeners) {
        try {
            listener->onData(event);
        } catch (...) {
            qWarning("rtt: listener onData failed");
        }
    }
}

void RttService::log(const QString &level, const QString &message)
{
    const RttLogEvent event{systemNowNs(), level, message};
    QVector<RttListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        listeners = listenersLocked();
    }
    for (RttListener *listener : listeners) {
        try {
            listener->onLog(event);
        } catch (...) {
            qWarning("rtt: listener onLog failed");
        }
    }
}

} // namespace egt::rtt
