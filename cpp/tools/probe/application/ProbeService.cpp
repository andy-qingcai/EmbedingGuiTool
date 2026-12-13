#include "tools/probe/application/ProbeService.h"

#include "tools/probe/application/Messages.h"
#include "tools/probe/domain/ProbeCommand.h"

#include <QDateTime>
#include <QDir>

#include <algorithm>
#include <stdexcept>

namespace egt::probe {

namespace {

qint64 nowNs()
{
    return QDateTime::currentMSecsSinceEpoch() * 1000000LL;
}

} // namespace

ProbeService::ProbeService(std::shared_ptr<ProbeRuntimePort> runtime, QString workspaceRoot)
    : m_runtime(std::move(runtime)), m_workspaceRoot(std::move(workspaceRoot))
{
    if (m_runtime) {
        m_runtime->setListener(this);
    }
}

ProbeService::~ProbeService()
{
    shutdown(3000);
}

void ProbeService::startServer(const ProbeConfig &config)
{
    // Validation happens before any state change and throws std::runtime_error.
    const ProbeCommand command = buildServerCommand(config);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_snapshot.flashRunning || m_snapshot.state == ProbeState::FlashRunning) {
            throw std::runtime_error(messages::flashAlreadyRunning().toStdString());
        }
        if (m_snapshot.serverRunning || m_snapshot.state == ProbeState::ServerStarting
            || m_snapshot.state == ProbeState::ServerStopping) {
            throw std::runtime_error(messages::serverAlreadyRunning().toStdString());
        }
    }

    const QString directory = ensureLogDirectory();
    const QString logPath = QDir(directory).filePath(QStringLiteral("server.log"));

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_expectServerStop = false;
        m_snapshot.state = ProbeState::ServerStarting;
        m_snapshot.backend = config.backend;
        m_snapshot.serverRunning = false;
        m_snapshot.serverLogPath = logPath;
        m_snapshot.logDirectory = directory;
        m_snapshot.hasError = false;
        m_snapshot.error.clear();
        m_snapshot.lastMessage = messages::serverStarting(config.backend, command);
    }

    log(QStringLiteral("info"), messages::serverStarting(config.backend, command));
    publish();
    m_runtime->startServer(command.program, command.arguments, logPath);
}

void ProbeService::stopServer()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (!m_snapshot.serverRunning && m_snapshot.state != ProbeState::ServerStarting) {
            throw std::runtime_error(messages::serverNotRunning().toStdString());
        }
        m_expectServerStop = true;
        m_snapshot.state = ProbeState::ServerStopping;
        m_snapshot.lastMessage = messages::serverStopping();
    }

    log(QStringLiteral("info"), messages::serverStopping());
    publish();
    m_runtime->stopServer();
}

void ProbeService::flash(const ProbeConfig &config)
{
    // Validation happens before any state change and throws std::runtime_error.
    const ProbeCommand command = buildFlashCommand(config);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (m_snapshot.flashRunning || m_snapshot.state == ProbeState::FlashRunning) {
            throw std::runtime_error(messages::flashAlreadyRunning().toStdString());
        }
        if (m_snapshot.serverRunning || m_snapshot.state == ProbeState::ServerStarting
            || m_snapshot.state == ProbeState::ServerStopping) {
            throw std::runtime_error(messages::stopServerBeforeFlash().toStdString());
        }
    }

    const QString directory = ensureLogDirectory();
    const QString logPath = QDir(directory).filePath(QStringLiteral("flash.log"));

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.state = ProbeState::FlashRunning;
        m_snapshot.backend = config.backend;
        m_snapshot.flashRunning = true;
        m_snapshot.flashLogPath = logPath;
        m_snapshot.logDirectory = directory;
        m_snapshot.hasError = false;
        m_snapshot.error.clear();
        m_snapshot.lastMessage = messages::flashStarting(command);
    }

    log(QStringLiteral("info"), messages::flashStarting(command));
    publish();
    m_runtime->startFlash(command.program, command.arguments, logPath);
}

ProbeSnapshot ProbeService::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void ProbeService::subscribe(ProbeListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_listeners.contains(listener)) {
        m_listeners.append(listener);
    }
}

void ProbeService::unsubscribe(ProbeListener *listener)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.removeAll(listener);
}

void ProbeService::shutdown(int timeoutMs)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            return;
        }
        m_shutDown = true;
    }

    if (m_runtime) {
        // Detach first: terminating the children must not deliver events into
        // a shutting-down service.
        m_runtime->setListener(nullptr);
        m_runtime->shutdown(timeoutMs);
    }

    QVector<ProbeListener *> listeners;
    ProbeSnapshot finalSnapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.state = ProbeState::Idle;
        m_snapshot.serverRunning = false;
        m_snapshot.flashRunning = false;
        m_snapshot.lastMessage = QStringLiteral("调试探针服务已停止。");
        ++m_snapshot.revision;
        finalSnapshot = m_snapshot;
        listeners = m_listeners;
        m_listeners.clear();
    }
    for (ProbeListener *listener : listeners) {
        listener->onSnapshot(finalSnapshot);
    }
}

QString ProbeService::ensureLogDirectory()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutDown) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
        if (!m_logDirectory.isEmpty()) {
            return m_logDirectory;
        }
    }
    QString error;
    const QString directory = m_runtime->prepareLogDirectory(m_workspaceRoot, &error);
    if (directory.isEmpty()) {
        throw std::runtime_error(
            (error.isEmpty() ? QStringLiteral("无法创建探针日志目录。") : error).toStdString());
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_logDirectory = directory;
        m_snapshot.logDirectory = directory;
    }
    return directory;
}

void ProbeService::publish()
{
    QVector<ProbeListener *> listeners;
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_snapshot.revision;
        snapshot = m_snapshot;
        listeners = m_listeners;
    }
    for (ProbeListener *listener : listeners) {
        listener->onSnapshot(snapshot);
    }
}

void ProbeService::log(const QString &level, const QString &message)
{
    ProbeLogEvent event;
    event.timestampNs = nowNs();
    event.level = level;
    event.message = message;
    QVector<ProbeListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        listeners = m_listeners;
    }
    for (ProbeListener *listener : listeners) {
        listener->onLog(event);
    }
}

void ProbeService::onRuntimeEvent(const ProbeRuntimeEvent &event)
{
    switch (event.kind) {
    case ProbeRuntimeEvent::Kind::Log:
        log(event.level.isEmpty() ? QStringLiteral("info") : event.level, event.message);
        return;

    case ProbeRuntimeEvent::Kind::ServerStarted: {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.state = ProbeState::ServerRunning;
            m_snapshot.serverRunning = true;
            m_snapshot.hasError = false;
            m_snapshot.error.clear();
            m_snapshot.lastMessage = QStringLiteral("GDB Server 已启动。");
        }
        log(QStringLiteral("info"), messages::serverStarted(event.result.logPath));
        publish();
        return;
    }

    case ProbeRuntimeEvent::Kind::ServerStopped: {
        bool expected = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            expected = m_expectServerStop;
            m_expectServerStop = false;
            m_snapshot.serverRunning = false;
            if (expected) {
                m_snapshot.state = ProbeState::Idle;
                m_snapshot.lastMessage = messages::serverStopped(event.result.exitCode);
            } else {
                m_snapshot.state = ProbeState::Error;
                m_snapshot.hasError = true;
                m_snapshot.error = messages::serverExitedUnexpectedly(
                    event.result.exitCode, event.result.summary);
                m_snapshot.lastMessage = m_snapshot.error;
            }
        }
        if (expected) {
            log(QStringLiteral("info"), messages::serverStopped(event.result.exitCode));
        } else {
            log(QStringLiteral("error"),
                messages::serverExitedUnexpectedly(event.result.exitCode, event.result.summary));
        }
        publish();
        return;
    }

    case ProbeRuntimeEvent::Kind::ServerFailed: {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.serverRunning = false;
            m_snapshot.state = ProbeState::Error;
            m_snapshot.hasError = true;
            m_snapshot.error = event.message;
            m_snapshot.lastMessage = event.message;
        }
        log(QStringLiteral("error"), event.message);
        publish();
        return;
    }

    case ProbeRuntimeEvent::Kind::FlashFinished: {
        const ProbeProcessResult result = event.result;
        QString message;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.flashRunning = false;
            m_snapshot.hasFlashResult = true;
            m_snapshot.lastFlashOk = result.ok;
            m_snapshot.lastExitCode = result.exitCode;
            if (result.ok) {
                m_snapshot.state = ProbeState::Idle;
                m_snapshot.hasError = false;
                m_snapshot.error.clear();
                message = messages::flashSucceeded(result.logPath);
            } else {
                m_snapshot.state = ProbeState::Error;
                m_snapshot.hasError = true;
                if (result.status == ProbeExitStatus::FailedToStart) {
                    message = messages::flashFailedToStart(result.summary);
                } else {
                    message = messages::flashFailed(result.exitCode, result.summary);
                }
                m_snapshot.error = message;
            }
            m_snapshot.lastMessage = message;
        }
        log(result.ok ? QStringLiteral("info") : QStringLiteral("error"), message);
        publish();
        return;
    }
    }
}

} // namespace egt::probe
