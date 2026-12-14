#pragma once

#include "tools/modbus/domain/pdu.h"

#include <QByteArray>
#include <QMetaType>
#include <QString>

#include <optional>

namespace egt::modbus {

enum class ModbusMode {
    Tcp,
    Rtu,
};

QString modbusModeLabel(ModbusMode mode);

enum class ModbusLinkState {
    Idle,
    Connecting,
    Connected,
};

QString modbusLinkStateLabel(ModbusLinkState state);
bool modbusLinkIsActive(ModbusLinkState state);

/// Everything needed to open one connection.
///
/// RTU attaches to `sessionId` when it is non-empty; otherwise the transport
/// opens the real serial `endpoint` at `baudRate`. The latter is the only path
/// that touches hardware, and it only runs from the user's 连接 click.
struct ModbusConnectionConfig {
    ModbusMode mode = ModbusMode::Tcp;
    QString host = QStringLiteral("127.0.0.1");
    int port = 502;
    QString sessionId;
    QString endpoint;
    int baudRate = 115200;
    int timeoutMs = 2000;
};

/// Throw ModbusValidationError for an unusable configuration.
void validateConnectionConfig(const ModbusConnectionConfig &config);

/// One open serial session offered for RTU attach.
struct ModbusSerialSession {
    QString id;
    QString label;
    int baudRate = 115200;
};

/// Published state of one Modbus connection and the last transaction.
struct ModbusSnapshot {
    quint64 revision = 0;
    ModbusLinkState state = ModbusLinkState::Idle;
    std::optional<ModbusConnectionConfig> config;
    std::optional<QString> error;
    std::optional<ModbusRequest> lastRequest;
    std::optional<ModbusResponse> lastResponse;
    QByteArray lastTxFrame;
    QByteArray lastRxFrame;
    quint64 requests = 0;
    quint64 responses = 0;
    quint64 exceptions = 0;
    quint64 timeouts = 0;
    quint64 protocolErrors = 0;
    quint64 txBytes = 0;
    quint64 rxBytes = 0;
    quint16 lastTransactionId = 0;
    bool busy = false;

    bool isConnected() const { return state == ModbusLinkState::Connected; }
    bool isActive() const { return modbusLinkIsActive(state); }
    bool canSend() const { return state == ModbusLinkState::Connected && !busy; }
};

enum class ModbusLogLevel {
    Info,
    Warning,
    Error,
};

QString modbusLogLevelLabel(ModbusLogLevel level);

struct ModbusLogEvent {
    qint64 timestampNs = 0;
    ModbusLogLevel level = ModbusLogLevel::Info;
    QString text;
};

} // namespace egt::modbus

Q_DECLARE_METATYPE(egt::modbus::ModbusSnapshot)
Q_DECLARE_METATYPE(egt::modbus::ModbusLogEvent)
