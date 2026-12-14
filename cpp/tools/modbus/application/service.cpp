#include "tools/modbus/application/service.h"

#include "tools/modbus/application/messages.h"
#include "tools/modbus/domain/errors.h"

namespace egt::modbus {

void validateConnectionConfig(const ModbusConnectionConfig &config)
{
    if (config.timeoutMs < 100 || config.timeoutMs > 60'000) {
        throw ModbusValidationError(
            QStringLiteral("超时必须在 100–60000 ms 之间，当前为 %1 ms")
                .arg(config.timeoutMs)
                .toStdString());
    }

    if (config.mode == ModbusMode::Tcp) {
        if (config.host.trimmed().isEmpty()) {
            throw ModbusValidationError("TCP 地址不能为空");
        }
        if (config.host != config.host.trimmed()) {
            throw ModbusValidationError("TCP 地址不能以空格开头或结尾");
        }
        if (config.port < 1 || config.port > 65'535) {
            throw ModbusValidationError(
                QStringLiteral("TCP 端口必须在 1–65535 之间，当前为 %1")
                    .arg(config.port)
                    .toStdString());
        }
        return;
    }

    if (config.sessionId.trimmed().isEmpty() && config.endpoint.trimmed().isEmpty()) {
        throw ModbusValidationError("RTU 需要选择已有串口会话，或填写串口端点");
    }
    if (config.endpoint != config.endpoint.trimmed()) {
        throw ModbusValidationError("串口端点不能以空格开头或结尾");
    }
    if (config.baudRate < 300 || config.baudRate > 4'000'000) {
        throw ModbusValidationError(
            QStringLiteral("波特率必须在 300–4000000 之间，当前为 %1")
                .arg(config.baudRate)
                .toStdString());
    }
}

ModbusService::ModbusService(ModbusTransportFactory transportFactory,
                             ModbusSessionProvider sessionProvider, int commandCapacity,
                             double pollIntervalSeconds)
    : m_sessionProvider(std::move(sessionProvider)),
      m_runtime(std::move(transportFactory), commandCapacity, pollIntervalSeconds)
{
}

ModbusService::~ModbusService()
{
    shutdown(3.0);
}

QList<ModbusSerialSession> ModbusService::serialSessions() const
{
    if (!m_sessionProvider) {
        return {};
    }
    return m_sessionProvider();
}

void ModbusService::connect(const ModbusConnectionConfig &config)
{
    requireRunning();
    validateConnectionConfig(config);
    m_runtime.requestConnect(config);
}

void ModbusService::disconnect()
{
    requireRunning();
    m_runtime.requestDisconnect();
}

void ModbusService::submit(const ModbusRequest &request)
{
    requireRunning();
    request.validate();
    m_runtime.requestSubmit(request);
}

ModbusSnapshot ModbusService::snapshot() const
{
    return m_runtime.snapshot();
}

Unsubscribe ModbusService::subscribe(ModbusListener *listener)
{
    Unsubscribe unsubscribe = m_runtime.addListener(listener);
    {
        std::lock_guard<std::mutex> lock(m_lifecycle);
        if (!m_shutDown) {
            return unsubscribe;
        }
    }
    unsubscribe();
    return []() {};
}

void ModbusService::shutdown(double timeoutSeconds)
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

void ModbusService::requireRunning() const
{
    std::lock_guard<std::mutex> lock(m_lifecycle);
    if (m_shutDown) {
        throw std::runtime_error(messages::serviceClosed().toStdString());
    }
}

} // namespace egt::modbus
