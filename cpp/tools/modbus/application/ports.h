#pragma once

#include "tools/modbus/application/dtos.h"
#include "tools/modbus/domain/errors.h"

#include <QByteArray>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

namespace egt::modbus {

/// Why a transport operation failed.
enum class TransportErrorKind {
    OpenFailed,
    ReceiveFailed,
    SendFailed,
    PeerClosed,
    NotReady,
};

/// Adapter-level failure, wrapped so no socket/serial detail leaks inward.
class ModbusTransportError : public ModbusError {
public:
    ModbusTransportError(TransportErrorKind kind, const QString &detail)
        : ModbusError(detail.toStdString()), m_kind(kind), m_detail(detail)
    {
    }

    TransportErrorKind kind() const { return m_kind; }
    const QString &detail() const { return m_detail; }

private:
    TransportErrorKind m_kind;
    QString m_detail;
};

/// One connection's byte pipe. Every method runs on the modbus-worker thread.
///
/// `open` is only called after the user pressed 连接; `close` is idempotent and
/// must only close what this transport opened (an attached serial session is
/// left alone). Implementations never call back into the application layer.
class ModbusTransport {
public:
    virtual ~ModbusTransport() = default;

    virtual void open(const ModbusConnectionConfig &config) = 0;
    virtual void close() = 0;

    /// Wait at most `timeoutSeconds`; raw RTU ADU or MBAP stream bytes.
    virtual std::optional<QByteArray> receive(double timeoutSeconds) = 0;
    virtual void send(const QByteArray &frame) = 0;

    virtual bool isOpen() const = 0;
    virtual QString description() const = 0;
};

using ModbusTransportFactory =
    std::function<std::unique_ptr<ModbusTransport>(const ModbusConnectionConfig &)>;
using ModbusSessionProvider = std::function<QList<ModbusSerialSession>()>;

} // namespace egt::modbus
