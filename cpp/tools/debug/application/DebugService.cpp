#include "application/DebugService.h"

#include "application/DebugMessages.h"
#include "domain/DebugError.h"

#include <QDebug>
#include <QString>

#include <algorithm>
#include <chrono>

namespace egt::debug {

namespace {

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

/// A remote refusal leaves the stream usable; everything else means the
/// protocol state is no longer trustworthy.
bool isFatal(DebugErrorKind kind)
{
    switch (kind) {
    case DebugErrorKind::Remote:
    case DebugErrorKind::InvalidArgument:
    case DebugErrorKind::Unsupported:
    case DebugErrorKind::NotConnected:
        return false;
    case DebugErrorKind::Generic:
    case DebugErrorKind::Connection:
    case DebugErrorKind::Timeout:
    case DebugErrorKind::Protocol:
    case DebugErrorKind::Checksum:
        return true;
    }
    return true;
}

bool sameBreakpoint(const DebugBreakpoint &breakpoint, quint64 address, bool hardware, int size)
{
    return breakpoint.address == address && breakpoint.hardware == hardware
        && breakpoint.size == size;
}

} // namespace

DebugService::DebugService(std::unique_ptr<DebugSessionFactory> factory,
                           std::unique_ptr<SymbolLoaderPort> symbolLoader,
                           std::unique_ptr<SourceLocatorFactoryPort> locatorFactory)
    : m_factory(std::move(factory)),
      m_symbolLoader(std::move(symbolLoader)),
      m_locatorFactory(std::move(locatorFactory))
{
    if (!m_factory) {
        throw std::invalid_argument("factory must not be null");
    }
    m_alive = std::make_shared<bool>(true);
    m_snapshot.host = QString::fromLatin1(DefaultHost);
    m_snapshot.port = DefaultPort;
    m_worker = std::thread(&DebugService::run, this);
}

DebugService::~DebugService()
{
    shutdown();
    if (m_worker.joinable()) {
        if (!onWorkerThread()) {
            m_worker.join();
        } else {
            // Destructing the service from its own worker cannot be joined;
            // detach only so the process does not abort.
            m_worker.detach();
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_alive) {
        *m_alive = false;
    }
}

bool DebugService::onWorkerThread() const
{
    return m_worker.joinable() && std::this_thread::get_id() == m_worker.get_id();
}

DebugService::PostResult DebugService::post(Command command)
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

DebugRequestResult DebugService::postRequest(Command command)
{
    switch (post(std::move(command))) {
    case PostResult::Accepted:
        return DebugRequestResult::success();
    case PostResult::Full:
        return DebugRequestResult::failure(messages::commandQueueFull());
    case PostResult::Shutdown:
        break;
    }
    return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                       messages::serviceClosed());
}

void DebugService::postStop()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    // Whoever waits on a queued disconnect must not hang: answer it now.
    for (const Command &command : m_commands) {
        if (command.disconnectSignal) {
            std::lock_guard<std::mutex> signalLock(command.disconnectSignal->mutex);
            command.disconnectSignal->done = true;
            command.disconnectSignal->cv.notify_all();
        }
    }
    m_commands.clear();
    Command stop;
    stop.kind = Command::Kind::StopWorker;
    m_commands.push_back(std::move(stop));
    m_commandReady.notify_all();
}

bool DebugService::waitFinished(int timeoutMs)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_finishedCv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                 [this]() { return m_finished; });
}

void DebugService::joinWorker()
{
    if (m_worker.joinable() && !onWorkerThread()) {
        m_worker.join();
    }
}

// ---- facade: connection ---------------------------------------------------------

DebugRequestResult DebugService::connect(const QString &host, int port)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
    }
    const QString canonical = host.trimmed();
    if (canonical.isEmpty()) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("GDB Server 地址不能为空"));
    }
    if (port < 1 || port > 65535) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("GDB Server 端口必须是 1..65535 的整数，收到 %1").arg(port));
    }
    Command command;
    command.kind = Command::Kind::Connect;
    command.host = canonical;
    command.port = port;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::disconnect()
{
    bool workerGone = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        workerGone = m_finished;
    }
    if (workerGone || onWorkerThread()) {
        disconnectNow();
        return DebugRequestResult::success();
    }
    auto signal = std::make_shared<DisconnectSignal>();
    Command command;
    command.kind = Command::Kind::Disconnect;
    command.disconnectSignal = signal;
    const DebugRequestResult posted = postRequest(std::move(command));
    if (!posted) {
        return posted;
    }
    std::unique_lock<std::mutex> lock(signal->mutex);
    if (!signal->cv.wait_for(lock, std::chrono::milliseconds(3000),
                             [&signal]() { return signal->done; })) {
        return DebugRequestResult::failure(messages::disconnectBusy(3.0));
    }
    return DebugRequestResult::success();
}

// ---- facade: execution ----------------------------------------------------------

DebugRequestResult DebugService::halt()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
    }
    Command command;
    command.kind = Command::Kind::Halt;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::resume()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
    }
    Command command;
    command.kind = Command::Kind::Resume;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::step()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
        if (m_snapshot.running) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::Running, messages::targetRunning(QStringLiteral("单步")));
        }
    }
    Command command;
    command.kind = Command::Kind::Step;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::reset()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
    }
    Command command;
    command.kind = Command::Kind::Reset;
    return postRequest(std::move(command));
}

// ---- facade: registers / memory -------------------------------------------------

DebugRequestResult DebugService::readRegisters()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
        if (m_snapshot.running) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::Running,
                messages::targetRunning(QStringLiteral("读取寄存器")));
        }
    }
    Command command;
    command.kind = Command::Kind::ReadRegisters;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::readMemory(quint64 address, int length)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
        if (m_snapshot.running) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::Running,
                messages::targetRunning(QStringLiteral("读取内存")));
        }
    }
    if (length < 1 || length > MaxMemoryBytes) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("读取长度必须是 1..%1 字节，收到 %2").arg(MaxMemoryBytes).arg(length));
    }
    if (address > 0xFFFFFFFFFFFFFFFFULL - static_cast<quint64>(length - 1)) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("读取范围越过 64 位地址空间"));
    }
    Command command;
    command.kind = Command::Kind::ReadMemory;
    command.address = address;
    command.length = length;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::writeMemory(quint64 address, const QByteArray &data)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
        if (m_snapshot.running) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::Running,
                messages::targetRunning(QStringLiteral("写内存")));
        }
    }
    if (data.isEmpty()) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("写入内容不能为空"));
    }
    if (data.size() > MaxMemoryBytes) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("一次最多写入 %1 字节，收到 %2").arg(MaxMemoryBytes).arg(data.size()));
    }
    if (address > 0xFFFFFFFFFFFFFFFFULL - static_cast<quint64>(data.size() - 1)) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("写入范围越过 64 位地址空间"));
    }
    Command command;
    command.kind = Command::Kind::WriteMemory;
    command.address = address;
    command.data = data;
    return postRequest(std::move(command));
}

// ---- facade: breakpoints / monitor ---------------------------------------------

DebugRequestResult DebugService::setBreakpoint(quint64 address, bool hardware, int size)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
        if (m_snapshot.running) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::Running,
                messages::targetRunning(QStringLiteral("设置断点")));
        }
        if (m_snapshot.breakpoints.size() >= MaxBreakpoints) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::InvalidArgument,
                QStringLiteral("断点最多 %1 个；请先移除一些").arg(MaxBreakpoints));
        }
    }
    if (size != 2 && size != 4) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("断点长度只能是 2 或 4 字节，收到 %1").arg(size));
    }
    if (address > 0xFFFFFFFFFFFFFFFFULL - static_cast<quint64>(size - 1)) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("断点地址越过 64 位地址空间"));
    }
    Command command;
    command.kind = Command::Kind::SetBreakpoint;
    command.address = address;
    command.hardware = hardware;
    command.size = size;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::clearBreakpoint(quint64 address, bool hardware, int size)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
        if (m_snapshot.running) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::Running,
                messages::targetRunning(QStringLiteral("清除断点")));
        }
    }
    if (size != 2 && size != 4) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("断点长度只能是 2 或 4 字节，收到 %1").arg(size));
    }
    if (address > 0xFFFFFFFFFFFFFFFFULL - static_cast<quint64>(size - 1)) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("断点地址越过 64 位地址空间"));
    }
    Command command;
    command.kind = Command::Kind::ClearBreakpoint;
    command.address = address;
    command.hardware = hardware;
    command.size = size;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::monitor(const QString &command)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
        if (!m_snapshot.connected) {
            return DebugRequestResult::failure(DebugRequestResult::Status::NotConnected,
                                               messages::notConnected());
        }
        if (m_snapshot.running) {
            return DebugRequestResult::failure(
                DebugRequestResult::Status::Running,
                messages::targetRunning(QStringLiteral("发送 monitor 命令")));
        }
    }
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty()) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("monitor 命令不能为空"));
    }
    if (trimmed.toUtf8().size() > MaxMonitorBytes) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("monitor 命令最多 %1 字节").arg(MaxMonitorBytes));
    }
    Command payload;
    payload.kind = Command::Kind::Monitor;
    payload.monitor = trimmed;
    return postRequest(std::move(payload));
}

// ---- facade: ELF symbols / source locations -------------------------------------

DebugRequestResult DebugService::loadElf(const QString &path, const QString &addr2linePath)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
    }
    if (!m_symbolLoader) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::Failed,
            QStringLiteral("当前调试服务没有配置 ELF 符号加载器"));
    }
    const QString canonical = path.trimmed();
    if (canonical.isEmpty()) {
        return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                           QStringLiteral("ELF 文件路径不能为空"));
    }
    if (canonical.toUtf8().size() > MaxElfPathBytes) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("ELF 文件路径最多 %1 字节").arg(MaxElfPathBytes));
    }
    const QString tool = addr2linePath.trimmed();
    if (tool.toUtf8().size() > MaxToolPathBytes) {
        return DebugRequestResult::failure(
            DebugRequestResult::Status::InvalidArgument,
            QStringLiteral("addr2line 路径最多 %1 字节").arg(MaxToolPathBytes));
    }
    Command command;
    command.kind = Command::Kind::LoadElf;
    command.path = canonical;
    command.tool = tool;
    return postRequest(std::move(command));
}

DebugRequestResult DebugService::clearElf()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return DebugRequestResult::failure(DebugRequestResult::Status::Shutdown,
                                               messages::serviceClosed());
        }
    }
    Command command;
    command.kind = Command::Kind::ClearElf;
    return postRequest(std::move(command));
}

DebugSymbolInfo DebugService::symbolInfo() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_symbolInfo;
}

QVector<ElfSymbol> DebugService::symbols(const QString &filter, int limit) const
{
    const int wanted = std::clamp(limit, 0, MaxSymbolRows);
    if (wanted == 0) {
        return {};
    }
    const QString needle = filter.trimmed();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_elf.valid) {
        return {};
    }
    QVector<ElfSymbol> matches;
    matches.reserve(std::min<qsizetype>(wanted, m_elf.symbols.size()));
    for (const ElfSymbol &symbol : m_elf.symbols) {
        if (!needle.isEmpty() && !symbol.name.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        matches.append(symbol);
        if (matches.size() >= wanted) {
            break;
        }
    }
    return matches;
}

std::optional<ElfSymbol> DebugService::functionAt(quint64 address) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const ElfSymbol *symbol = m_elf.valid ? m_elf.functionAt(address) : nullptr;
    if (symbol == nullptr) {
        return std::nullopt;
    }
    return *symbol;
}

// ---- facade: observation --------------------------------------------------------

DebugSnapshot DebugService::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

DebugUnsubscribe DebugService::subscribe(DebugListener *listener)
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

void DebugService::shutdown(int timeoutMs)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return;
        }
        m_shutDown = true;
    }
    if (onWorkerThread()) {
        // A listener asked for the shutdown; the sentinel ends the loop once
        // this callback returns and joining ourselves is impossible.
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.running = false;
        }
        postStop();
        closeSession();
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
    qWarning("debug: %s", messages::workerBusy(timeoutMs / 1000.0).toUtf8().constData());
    abortSession();
    waitFinished(300);
    joinWorker();
    resetAfterStop();
}

// ---- worker ---------------------------------------------------------------------

void DebugService::run()
{
    try {
        for (;;) {
            Command command;
            bool hasCommand = false;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_commandReady.wait_for(lock, std::chrono::milliseconds(500),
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
                    fail(messages::internalError(exceptionText(error)), false);
                } catch (...) {
                    fail(messages::internalError(QStringLiteral("未知错误")), false);
                }
            }
        }
    } catch (...) {
        // One command must not kill the worker; the loop above already maps
        // command failures to the snapshot.
    }
    closeSession();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.connected = false;
        m_snapshot.running = false;
        if (m_snapshot.state != DebugState::Error) {
            m_snapshot.state = DebugState::Disconnected;
        }
        m_finished = true;
    }
    m_finishedCv.notify_all();
}

void DebugService::execute(const Command &command)
{
    if (command.kind == Command::Kind::StopWorker) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_snapshot.commandsSent;
    }
    switch (command.kind) {
    case Command::Kind::Connect:
        handleConnect(command.host, command.port);
        break;
    case Command::Kind::Disconnect:
        handleDisconnect();
        if (command.disconnectSignal) {
            std::lock_guard<std::mutex> lock(command.disconnectSignal->mutex);
            command.disconnectSignal->done = true;
            command.disconnectSignal->cv.notify_all();
        }
        break;
    case Command::Kind::Halt:
        handleHalt();
        break;
    case Command::Kind::Resume:
        handleResume();
        break;
    case Command::Kind::Step:
        handleStep();
        break;
    case Command::Kind::Reset:
        handleReset();
        break;
    case Command::Kind::ReadRegisters:
        handleReadRegisters();
        break;
    case Command::Kind::ReadMemory:
        handleReadMemory(command.address, command.length);
        break;
    case Command::Kind::WriteMemory:
        handleWriteMemory(command.address, command.data);
        break;
    case Command::Kind::SetBreakpoint:
        handleSetBreakpoint(command.address, command.hardware, command.size);
        break;
    case Command::Kind::ClearBreakpoint:
        handleClearBreakpoint(command.address, command.hardware, command.size);
        break;
    case Command::Kind::Monitor:
        handleMonitor(command.monitor);
        break;
    case Command::Kind::LoadElf:
        handleLoadElf(command.path, command.tool);
        break;
    case Command::Kind::ClearElf:
        handleClearElf();
        break;
    case Command::Kind::StopWorker:
        break;
    }
}

// ---- commands -------------------------------------------------------------------

void DebugService::handleConnect(const QString &host, int port)
{
    closeSession();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.host = host;
        m_snapshot.port = port;
        m_snapshot.state = DebugState::Connecting;
        m_snapshot.connected = false;
        m_snapshot.running = false;
        m_snapshot.hasStop = false;
        m_snapshot.stop = StopReply{};
        m_snapshot.registers.clear();
        m_snapshot.registersValid = false;
        m_snapshot.memory = DebugMemoryView{};
        m_snapshot.breakpoints.clear();
        m_snapshot.lastMonitorOutput.clear();
        m_snapshot.hasError = false;
        m_snapshot.error.clear();
        m_snapshot.commandsSent = 0;
        m_snapshot.repliesReceived = 0;
        m_snapshot.pc = DebugPcInfo{};
    }
    publish();
    log(QStringLiteral("info"), messages::connecting(host, port));

    auto failConnect = [this, &host, &port](const QString &reason) {
        const QString message = messages::connectFailed(host, port, reason);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.state = DebugState::Error;
            m_snapshot.connected = false;
            m_snapshot.running = false;
            m_snapshot.hasError = true;
            m_snapshot.error = message;
        }
        publish();
        log(QStringLiteral("error"), message);
    };

    std::shared_ptr<DebugSessionPort> session;
    try {
        std::unique_ptr<DebugSessionPort> opened = m_factory->open(host, port);
        if (!opened) {
            failConnect(QStringLiteral("会话工厂返回了空会话"));
            return;
        }
        session = std::shared_ptr<DebugSessionPort>(std::move(opened));
        // Publish the handle before the handshake: a forced shutdown can then
        // abort the socket instead of waiting for every request timeout.
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_session = session;
        }
    } catch (const DebugError &error) {
        failConnect(error.message());
        return;
    } catch (const std::exception &error) {
        failConnect(exceptionText(error));
        return;
    } catch (...) {
        failConnect(QStringLiteral("未知错误"));
        return;
    }

    StopReply stop;
    try {
        stop = session->queryStop();
    } catch (const DebugError &error) {
        closeSession();
        failConnect(QStringLiteral("查询初始状态失败：%1").arg(error.message()));
        return;
    } catch (const std::exception &error) {
        closeSession();
        failConnect(QStringLiteral("查询初始状态失败：%1").arg(exceptionText(error)));
        return;
    }

    QString warning;
    RegisterSet registers;
    try {
        registers = session->readRegisters();
    } catch (const DebugError &error) {
        // An unsupported (empty) g reply is only a warning: the connection is
        // still useful for memory and breakpoints. A lost or silent socket is
        // not.
        const bool connectionLost = error.kind() == DebugErrorKind::Connection
            || error.kind() == DebugErrorKind::Checksum || error.kind() == DebugErrorKind::Timeout;
        if (connectionLost) {
            closeSession();
            failConnect(QStringLiteral("读取初始寄存器失败：%1").arg(error.message()));
            return;
        }
        warning = QStringLiteral("读取初始寄存器失败：%1").arg(error.message());
    } catch (const std::exception &error) {
        warning = QStringLiteral("读取初始寄存器失败：%1").arg(exceptionText(error));
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.connected = true;
        m_snapshot.running = false;
        m_snapshot.state = DebugState::Halted;
        m_snapshot.hasStop = true;
        m_snapshot.stop = stop;
        m_snapshot.registers = registers.registers;
        m_snapshot.registersValid = !registers.registers.isEmpty();
        m_snapshot.hasError = false;
        m_snapshot.error.clear();
        ++m_snapshot.repliesReceived;
    }
    const DebugPcInfo pc = makePcInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.pc = pc;
    }
    publish();
    log(QStringLiteral("info"), messages::connected(host, port));
    log(QStringLiteral("info"), describeStopReply(stop));
    if (!warning.isEmpty()) {
        log(QStringLiteral("warning"), warning);
    }
    if (!registers.registers.isEmpty() && !registers.complete()) {
        log(QStringLiteral("warning"), messages::registersShort(registers.registers.size()));
    }
}

void DebugService::handleDisconnect()
{
    bool wasConnected = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        wasConnected = m_snapshot.connected;
        m_snapshot.connected = false;
        m_snapshot.running = false;
        m_snapshot.state = DebugState::Disconnected;
        m_snapshot.hasStop = false;
        m_snapshot.stop = StopReply{};
        m_snapshot.registers.clear();
        m_snapshot.registersValid = false;
        m_snapshot.memory = DebugMemoryView{};
        m_snapshot.breakpoints.clear();
        m_snapshot.lastMonitorOutput.clear();
        m_snapshot.hasError = false;
        m_snapshot.error.clear();
        m_snapshot.pc = DebugPcInfo{};
    }
    closeSession();
    publish();
    if (wasConnected) {
        log(QStringLiteral("info"), messages::disconnected());
    }
}

void DebugService::disconnectNow()
{
    handleDisconnect();
}

void DebugService::handleHalt()
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
    }
    if (!running) {
        log(QStringLiteral("info"), messages::alreadyHalted());
        return;
    }

    StopReply stop;
    try {
        stop = session->halt();
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    QString warning;
    refreshRegisters(session, &warning);
    const DebugPcInfo pc = makePcInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.running = false;
        m_snapshot.state = DebugState::Halted;
        m_snapshot.hasStop = true;
        m_snapshot.stop = stop;
        m_snapshot.pc = pc;
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), describeStopReply(stop));
    if (!warning.isEmpty()) {
        log(QStringLiteral("warning"), warning);
    }
}

void DebugService::handleResume()
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool alreadyRunning = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        alreadyRunning = m_snapshot.running;
    }
    if (alreadyRunning) {
        log(QStringLiteral("info"), messages::alreadyRunning());
        return;
    }

    ContinueOutcome outcome;
    try {
        outcome = session->resume();
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    if (outcome.stopped) {
        QString warning;
        refreshRegisters(session, &warning);
        const DebugPcInfo pc = makePcInfo();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.running = false;
            m_snapshot.state = DebugState::Halted;
            m_snapshot.hasStop = true;
            m_snapshot.stop = outcome.stop;
            m_snapshot.pc = pc;
            clearErrorLocked();
            ++m_snapshot.repliesReceived;
        }
        publish();
        log(QStringLiteral("info"),
            QStringLiteral("继续后目标立即停止：%1").arg(describeStopReply(outcome.stop)));
        if (!warning.isEmpty()) {
            log(QStringLiteral("warning"), warning);
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.running = true;
        m_snapshot.state = DebugState::Running;
        m_snapshot.registersValid = false;
        m_snapshot.pc = DebugPcInfo{};
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), QStringLiteral("目标继续运行"));
}

void DebugService::handleStep()
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
    }
    if (running) {
        fail(messages::targetRunning(QStringLiteral("单步")), false);
        return;
    }

    StopReply stop;
    try {
        stop = session->step();
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    QString warning;
    refreshRegisters(session, &warning);
    const DebugPcInfo pc = makePcInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.running = false;
        m_snapshot.state = DebugState::Halted;
        m_snapshot.hasStop = true;
        m_snapshot.stop = stop;
        m_snapshot.pc = pc;
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), describeStopReply(stop));
    if (!warning.isEmpty()) {
        log(QStringLiteral("warning"), warning);
    }
}

void DebugService::handleReset()
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }

    QString note;
    try {
        note = session->reset();
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    QString warning;
    refreshRegisters(session, &warning);
    const DebugPcInfo pc = makePcInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.running = false;
        m_snapshot.state = DebugState::Halted;
        m_snapshot.hasStop = false;
        m_snapshot.stop = StopReply{};
        m_snapshot.pc = pc;
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), messages::resetDone(note));
    if (!warning.isEmpty()) {
        log(QStringLiteral("warning"), warning);
    }
}

void DebugService::handleReadRegisters()
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
    }
    if (running) {
        fail(messages::targetRunning(QStringLiteral("读取寄存器")), false);
        return;
    }

    RegisterSet set;
    try {
        set = session->readRegisters();
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.registers = set.registers;
        m_snapshot.registersValid = !set.registers.isEmpty();
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    const DebugPcInfo pc = makePcInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.pc = pc;
    }
    publish();
    log(QStringLiteral("info"), messages::registersRead(set.registers.size()));
    if (!set.complete()) {
        log(QStringLiteral("warning"), messages::registersShort(set.registers.size()));
    }
}

void DebugService::handleReadMemory(quint64 address, int length)
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
    }
    if (running) {
        fail(messages::targetRunning(QStringLiteral("读取内存")), false);
        return;
    }

    QByteArray data;
    try {
        data = session->readMemory(address, length);
    } catch (const DebugError &error) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.memory.valid = false;
            m_snapshot.memory.address = address;
            m_snapshot.memory.data.clear();
            m_snapshot.memory.error = error.message();
        }
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.memory.valid = false;
            m_snapshot.memory.address = address;
            m_snapshot.memory.data.clear();
            m_snapshot.memory.error = exceptionText(error);
        }
        fail(exceptionText(error), true);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.memory.valid = true;
        m_snapshot.memory.address = address;
        m_snapshot.memory.data = data;
        m_snapshot.memory.error.clear();
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), messages::memoryRead(address, data.size()));
    if (data.size() != length) {
        log(QStringLiteral("warning"),
            QStringLiteral("只读到 %1/%2 字节（目标返回的数据较短）").arg(data.size()).arg(length));
    }
}

void DebugService::handleWriteMemory(quint64 address, const QByteArray &data)
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
    }
    if (running) {
        fail(messages::targetRunning(QStringLiteral("写内存")), false);
        return;
    }

    try {
        session->writeMemory(address, data);
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    // Read the block back so the hex display shows what the target now holds.
    QString warning;
    QByteArray readback;
    try {
        readback = session->readMemory(address, data.size());
    } catch (const DebugError &error) {
        warning = QStringLiteral("写入成功，但回读失败：%1").arg(error.message());
    } catch (const std::exception &error) {
        warning = QStringLiteral("写入成功，但回读失败：%1").arg(exceptionText(error));
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.memory.valid = !readback.isEmpty();
        m_snapshot.memory.address = address;
        m_snapshot.memory.data = readback;
        m_snapshot.memory.error = warning;
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), messages::memoryWrite(address, data.size()));
    if (!warning.isEmpty()) {
        log(QStringLiteral("warning"), warning);
    }
}

void DebugService::handleSetBreakpoint(quint64 address, bool hardware, int size)
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    bool duplicate = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
        for (const DebugBreakpoint &breakpoint : m_snapshot.breakpoints) {
            if (sameBreakpoint(breakpoint, address, hardware, size)) {
                duplicate = true;
                break;
            }
        }
    }
    if (running) {
        fail(messages::targetRunning(QStringLiteral("设置断点")), false);
        return;
    }
    if (duplicate) {
        log(QStringLiteral("info"), messages::breakpointExists(address, hardware));
        return;
    }

    try {
        session->setBreakpoint(hardware, address, size);
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.breakpoints.append(DebugBreakpoint{address, hardware, size});
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), messages::breakpointSet(address, hardware));
}

void DebugService::handleClearBreakpoint(quint64 address, bool hardware, int size)
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
    }
    if (running) {
        fail(messages::targetRunning(QStringLiteral("清除断点")), false);
        return;
    }

    try {
        session->clearBreakpoint(hardware, address, size);
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (int index = m_snapshot.breakpoints.size() - 1; index >= 0; --index) {
            if (sameBreakpoint(m_snapshot.breakpoints.at(index), address, hardware, size)) {
                m_snapshot.breakpoints.removeAt(index);
            }
        }
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), messages::breakpointCleared(address, hardware));
}

void DebugService::handleMonitor(const QString &command)
{
    const std::shared_ptr<DebugSessionPort> session = sessionLocked();
    if (!session) {
        fail(messages::notConnected(), false);
        return;
    }
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        running = m_snapshot.running;
    }
    if (running) {
        fail(messages::targetRunning(QStringLiteral("发送 monitor 命令")), false);
        return;
    }

    QString output;
    try {
        output = session->monitor(command);
    } catch (const DebugError &error) {
        fail(error.message(), isFatal(error.kind()));
        return;
    } catch (const std::exception &error) {
        fail(exceptionText(error), true);
        return;
    }

    if (output.size() > MaxMonitorOutput) {
        output = output.left(MaxMonitorOutput)
            + QStringLiteral("\n…（monitor 输出已截断，共超过 %1 字符）").arg(MaxMonitorOutput);
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.lastMonitorOutput = output;
        clearErrorLocked();
        ++m_snapshot.repliesReceived;
    }
    publish();
    log(QStringLiteral("info"), messages::monitorSent(command));
    if (output.trimmed().isEmpty()) {
        log(QStringLiteral("info"), messages::monitorNoOutput());
    } else {
        log(QStringLiteral("info"), output);
    }
}

void DebugService::handleLoadElf(const QString &path, const QString &tool)
{
    if (!m_symbolLoader) {
        const QString message = QStringLiteral("当前调试服务没有配置 ELF 符号加载器");
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_symbolInfo.error = message;
            ++m_symbolInfo.revision;
            m_snapshot.symbols = m_symbolInfo;
        }
        publish();
        log(QStringLiteral("error"), message);
        return;
    }

    ElfSymbolTable table;
    try {
        table = m_symbolLoader->load(path);
    } catch (const std::exception &error) {
        table.error = QStringLiteral("读取 ELF 失败：%1").arg(exceptionText(error));
    } catch (...) {
        table.error = QStringLiteral("读取 ELF 失败：未知错误");
    }
    if (!table.valid) {
        const QString message = messages::elfLoadFailed(path, table.error);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            // Keep a previously loaded table usable, but report this attempt.
            m_symbolInfo.error = message;
            ++m_symbolInfo.revision;
            m_snapshot.symbols = m_symbolInfo;
        }
        publish();
        log(QStringLiteral("error"), message);
        return;
    }

    std::unique_ptr<SourceLocatorPort> locator;
    QString locatorWarning;
    if (!m_locatorFactory) {
        locatorWarning = QStringLiteral("没有配置 addr2line 定位器（符号可用，源码位置不可用）");
    } else {
        try {
            locator = m_locatorFactory->create(path, tool);
            if (!locator) {
                locatorWarning = QStringLiteral("addr2line 定位器工厂返回了空对象（源码位置不可用）");
            }
        } catch (const std::exception &error) {
            locatorWarning = QStringLiteral("创建 addr2line 定位器失败：%1")
                                 .arg(exceptionText(error));
        } catch (...) {
            locatorWarning = QStringLiteral("创建 addr2line 定位器失败：未知错误");
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_elf = table;
        m_symbolInfo.loaded = true;
        m_symbolInfo.is64Bit = table.is64Bit;
        m_symbolInfo.truncated = table.truncated;
        m_symbolInfo.count = static_cast<int>(table.symbols.size());
        m_symbolInfo.path = path;
        m_symbolInfo.tableName = table.tableName;
        m_symbolInfo.error = locatorWarning;
        ++m_symbolInfo.revision;
        m_snapshot.symbols = m_symbolInfo;
        m_locationCacheValid = false;
    }
    m_locator = std::move(locator);

    const DebugPcInfo pc = makePcInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.pc = pc;
    }
    publish();
    log(QStringLiteral("info"),
        messages::elfLoaded(path, static_cast<int>(table.symbols.size()), table.tableName));
    if (table.truncated) {
        log(QStringLiteral("warning"), messages::elfTruncated(MaxElfSymbols));
    }
    if (!locatorWarning.isEmpty()) {
        log(QStringLiteral("warning"), locatorWarning);
    }
}

void DebugService::handleClearElf()
{
    quint64 revision = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        revision = m_symbolInfo.revision + 1;
        m_elf = ElfSymbolTable{};
        m_symbolInfo = DebugSymbolInfo{};
        m_symbolInfo.revision = revision;
        m_snapshot.symbols = m_symbolInfo;
        m_locationCacheValid = false;
    }
    m_locator.reset();

    const DebugPcInfo pc = makePcInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.pc = pc;
    }
    publish();
    log(QStringLiteral("info"), messages::elfCleared());
}

// ---- state helpers --------------------------------------------------------------

std::shared_ptr<DebugSessionPort> DebugService::sessionLocked() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_session;
}

void DebugService::refreshRegisters(const std::shared_ptr<DebugSessionPort> &session,
                                    QString *warning)
{
    if (!session) {
        if (warning != nullptr) {
            *warning = messages::notConnected();
        }
        return;
    }
    try {
        const RegisterSet set = session->readRegisters();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.registers = set.registers;
        m_snapshot.registersValid = !set.registers.isEmpty();
        if (warning != nullptr && !set.registers.isEmpty() && !set.complete()) {
            *warning = messages::registersShort(set.registers.size());
        }
    } catch (const DebugError &error) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.registersValid = false;
        }
        if (warning != nullptr) {
            *warning = QStringLiteral("刷新寄存器失败：%1").arg(error.message());
        }
    } catch (const std::exception &error) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.registersValid = false;
        }
        if (warning != nullptr) {
            *warning = QStringLiteral("刷新寄存器失败：%1").arg(exceptionText(error));
        }
    }
}

DebugPcInfo DebugService::makePcInfo()
{
    DebugPcInfo info;
    bool havePc = false;
    quint64 symbolRevision = 0;
    bool haveSymbol = false;
    QString symbolName;
    quint64 symbolAddress = 0;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_snapshot.registersValid) {
            return info;
        }
        for (const RegisterValue &registerValue : m_snapshot.registers) {
            if (registerValue.name == QLatin1String("pc")) {
                info.valid = true;
                info.address = normalizeCodeAddress(registerValue.value);
                havePc = true;
                break;
            }
        }
        if (!havePc) {
            return info;
        }
        if (m_elf.valid) {
            const ElfSymbol *symbol = m_elf.functionAt(info.address);
            if (symbol != nullptr) {
                haveSymbol = true;
                symbolName = symbol->name;
                symbolAddress = symbol->address();
            }
        }
        symbolRevision = m_symbolInfo.revision;
    }

    if (haveSymbol) {
        info.symbol = symbolName;
        info.symbolAddress = symbolAddress;
        info.offset = info.address >= symbolAddress
            ? static_cast<qint64>(info.address - symbolAddress)
            : 0;
    }

    // Worker-only locator: commands are serialized, so no lock is needed and
    // the external tool must never run while the mutex is held.
    if (!m_locator) {
        return info;
    }

    SourceLocation location;
    if (m_locationCacheValid && m_locationCacheRevision == symbolRevision
        && m_locationCacheAddress == info.address) {
        location = m_locationCache;
    } else {
        location = m_locator->locate(info.address);
        m_locationCache = location;
        m_locationCacheValid = true;
        m_locationCacheRevision = symbolRevision;
        m_locationCacheAddress = info.address;
    }
    if (location.hasFunction) {
        info.function = location.function;
    }
    info.file = location.file;
    info.line = location.line;
    info.hasSource = location.hasSource;
    if (!location.error.isEmpty()) {
        info.error = location.error;
    }
    return info;
}

void DebugService::publish()
{
    DebugSnapshot copy;
    QVector<DebugListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_snapshot.revision;
        copy = m_snapshot;
        listeners = m_listeners;
    }
    for (DebugListener *listener : listeners) {
        try {
            listener->onSnapshot(copy);
        } catch (const std::exception &error) {
            qWarning("debug: a snapshot listener failed: %s", error.what());
        } catch (...) {
            qWarning("debug: a snapshot listener failed");
        }
    }
}

void DebugService::log(const QString &level, const QString &message)
{
    const DebugLogEvent event{systemNowNs(), level, message};
    QVector<DebugListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        listeners = m_listeners;
    }
    for (DebugListener *listener : listeners) {
        try {
            listener->onLog(event);
        } catch (const std::exception &error) {
            qWarning("debug: a log listener failed: %s", error.what());
        } catch (...) {
            qWarning("debug: a log listener failed");
        }
    }
}

void DebugService::fail(const QString &message, bool fatal)
{
    std::shared_ptr<DebugSessionPort> stale;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.hasError = true;
        m_snapshot.error = message;
        if (fatal) {
            stale = std::move(m_session);
            m_snapshot.connected = false;
            m_snapshot.running = false;
            m_snapshot.state = DebugState::Error;
            m_snapshot.registersValid = false;
            // The PC in the registers no longer describes a live session.
            m_snapshot.pc = DebugPcInfo{};
            // We no longer know which breakpoints the target still has.
            m_snapshot.breakpoints.clear();
        } else if (m_snapshot.connected) {
            m_snapshot.state = m_snapshot.running ? DebugState::Running : DebugState::Halted;
        }
    }
    if (stale) {
        try {
            stale->close();
        } catch (...) {
            qWarning("debug: closing the failed GDB session failed");
        }
    }
    publish();
    log(QStringLiteral("error"), message);
}

void DebugService::closeSession()
{
    std::shared_ptr<DebugSessionPort> session;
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
        qWarning("debug: closing the GDB session failed");
    }
}

void DebugService::abortSession()
{
    // Keep a reference in m_session so the QTcpSocket stays owned by the
    // worker thread; the worker clears it on its way out.
    std::shared_ptr<DebugSessionPort> session;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        session = m_session;
    }
    if (!session) {
        return;
    }
    try {
        session->close();
    } catch (...) {
        qWarning("debug: aborting the GDB session failed");
    }
}

void DebugService::clearErrorLocked()
{
    m_snapshot.hasError = false;
    m_snapshot.error.clear();
}

void DebugService::resetAfterStop()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_session.reset();
    m_snapshot.connected = false;
    m_snapshot.running = false;
    m_snapshot.state = DebugState::Disconnected;
    m_snapshot.hasStop = false;
    m_snapshot.stop = StopReply{};
    m_snapshot.registers.clear();
    m_snapshot.registersValid = false;
    m_snapshot.memory = DebugMemoryView{};
    m_snapshot.breakpoints.clear();
    m_snapshot.lastMonitorOutput.clear();
    m_snapshot.pc = DebugPcInfo{};
    m_snapshot.hasError = false;
    m_snapshot.error.clear();
    ++m_snapshot.revision;
    m_listeners.clear();
}

} // namespace egt::debug
