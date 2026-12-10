#include "tools/socket/application/service.h"

#include "tools/socket/application/messages.h"
#include "tools/socket/domain/errors.h"

namespace egt::socket {

SocketService::SocketService(TransportFactory transportFactory, int commandCapacity,
                             double pollIntervalSeconds)
    : m_runtime(std::move(transportFactory), commandCapacity, pollIntervalSeconds)
{
}

SocketService::~SocketService()
{
    shutdown(3.0);
}

void SocketService::connect(const Endpoint &endpoint)
{
    requireRunning();
    m_runtime.requestOpen(NetMode::TcpClient, endpoint);
}

void SocketService::listen(const Endpoint &endpoint)
{
    requireRunning();
    if (!endpoint.isLoopback()) {
        throw LoopbackRequiredError(messages::listenLoopbackOnly(endpoint.host()).toStdString());
    }
    m_runtime.requestOpen(NetMode::TcpServer, endpoint);
}

void SocketService::bind(const Endpoint &endpoint)
{
    requireRunning();
    if (!endpoint.isLoopback()) {
        throw LoopbackRequiredError(messages::bindLoopbackOnly(endpoint.host()).toStdString());
    }
    m_runtime.requestOpen(NetMode::Udp, endpoint);
}

void SocketService::disconnect()
{
    requireRunning();
    m_runtime.requestDisconnect();
}

void SocketService::send(const QByteArray &data)
{
    requireRunning();
    if (data.isEmpty()) {
        throw SocketToolError(messages::emptyPayload().toStdString());
    }
    m_runtime.requestSend(data);
}

NetSnapshot SocketService::snapshot() const
{
    return m_runtime.snapshot();
}

Unsubscribe SocketService::subscribe(NetListener *listener)
{
    Unsubscribe unsubscribe = m_runtime.addListener(listener);
    {
        std::lock_guard<std::mutex> lock(m_lifecycle);
        if (!m_shutDown) {
            return unsubscribe;
        }
    }
    unsubscribe(); // shutdown won the race: it dropped every listener
    return []() {};
}

void SocketService::shutdown(double timeoutSeconds)
{
    {
        std::lock_guard<std::mutex> lock(m_lifecycle);
        if (m_shutDown) {
            return;
        }
        m_shutDown = true;
    }
    m_runtime.stop(timeoutSeconds);
    m_runtime.dropListeners();
}

void SocketService::requireRunning() const
{
    std::lock_guard<std::mutex> lock(m_lifecycle);
    if (m_shutDown) {
        throw std::runtime_error(messages::serviceClosed().toStdString());
    }
}

} // namespace egt::socket
