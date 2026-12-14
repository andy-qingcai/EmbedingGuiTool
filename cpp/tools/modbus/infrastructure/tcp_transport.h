#pragma once

#include "tools/modbus/application/ports.h"

#include <QByteArray>
#include <QString>

#include <memory>
#include <optional>

class QTcpSocket;

namespace egt::modbus {

/// Modbus TCP over one connected QTcpSocket. All methods run on the
/// modbus-worker thread; `open` is only reached after the user pressed 连接.
class TcpModbusTransport final : public ModbusTransport {
public:
    TcpModbusTransport();
    ~TcpModbusTransport() override;

    TcpModbusTransport(const TcpModbusTransport &) = delete;
    TcpModbusTransport &operator=(const TcpModbusTransport &) = delete;

    void open(const ModbusConnectionConfig &config) override;
    void close() override;
    std::optional<QByteArray> receive(double timeoutSeconds) override;
    void send(const QByteArray &frame) override;
    bool isOpen() const override;
    QString description() const override;

private:
    std::unique_ptr<QTcpSocket> m_socket;
    QString m_description;
};

} // namespace egt::modbus
