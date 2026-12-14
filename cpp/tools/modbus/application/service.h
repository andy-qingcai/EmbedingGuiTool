#pragma once

#include "tools/modbus/application/facade.h"
#include "tools/modbus/application/ports.h"
#include "tools/modbus/application/runtime.h"

#include <mutex>

namespace egt::modbus {

/// Application facade: synchronous validation, one worker, clean shutdown.
///
/// `connect` validates the configuration and posts one command; `submit`
/// validates the request and refuses while another is in flight. Nothing is
/// opened on construction.
class ModbusService final : public ModbusApi {
public:
    explicit ModbusService(ModbusTransportFactory transportFactory,
                           ModbusSessionProvider sessionProvider = {},
                           int commandCapacity = 32, double pollIntervalSeconds = 0.01);
    ~ModbusService() override;

    ModbusService(const ModbusService &) = delete;
    ModbusService &operator=(const ModbusService &) = delete;

    QList<ModbusSerialSession> serialSessions() const override;
    void connect(const ModbusConnectionConfig &config) override;
    void disconnect() override;
    void submit(const ModbusRequest &request) override;

    ModbusSnapshot snapshot() const override;
    Unsubscribe subscribe(ModbusListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    void requireRunning() const;

    mutable std::mutex m_lifecycle;
    bool m_shutDown = false;
    ModbusSessionProvider m_sessionProvider;
    ModbusRuntime m_runtime;
};

} // namespace egt::modbus
