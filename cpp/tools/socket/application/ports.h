#pragma once

#include "tools/socket/domain/endpoint.h"
#include "tools/socket/domain/errors.h"
#include "tools/socket/domain/mode.h"

#include <QByteArray>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

namespace egt::socket {

/// Why a transport operation failed.
enum class TransportErrorKind {
    OpenFailed,
    AcceptFailed,
    ReceiveFailed,
    SendFailed,
    PeerClosed,
    NotReady,
};

/// An adapter-level socket failure, wrapped so no OS error leaks inward.
class TransportError : public SocketToolError {
public:
    TransportError(TransportErrorKind kind, const QString &detail)
        : SocketToolError(detail.toStdString()), m_kind(kind), m_detail(detail)
    {
    }

    TransportErrorKind kind() const { return m_kind; }

    /// The adapter's own sentence (usually the OS error text).
    const QString &detail() const { return m_detail; }

private:
    TransportErrorKind m_kind;
    QString m_detail;
};

/// One received payload and the peer it came from (UDP / TCP server).
struct ReceiveResult {
    QByteArray data;
    std::optional<QString> peer;
};

/// One socket, opened only when the user asked for it.
///
/// Every method is called on the session's worker thread. Implementations never
/// call back into the application layer; they return values or throw
/// TransportError. Blocking waits are bounded by the timeout so the worker can
/// react to a disconnect command promptly.
class NetTransport {
public:
    virtual ~NetTransport() = default;

    /// Create the socket: dial, listen, or bind, according to `mode`.
    virtual void open(NetMode mode, const Endpoint &endpoint) = 0;

    /// Wait at most `timeoutSeconds` for a client; its address, or nullopt.
    virtual std::optional<QString> accept(double timeoutSeconds) = 0;

    /// Wait at most `timeoutSeconds`; (payload, peer), or nullopt on timeout.
    ///
    /// Throws TransportError with PeerClosed when the stream ends (TCP), or
    /// ReceiveFailed for any other failure.
    virtual std::optional<ReceiveResult> receive(double timeoutSeconds) = 0;

    /// Send `data`; returns the number of bytes written (UDP: the datagram size).
    virtual qint64 send(const QByteArray &data) = 0;

    /// Close every socket this transport owns. Idempotent.
    virtual void close() = 0;

    /// The peer last accepted/received from (UDP reply target), if any.
    virtual std::optional<QString> peer() const = 0;

    /// Number of live peers: accepted clients for a server, 1 for a connected
    /// client, 0 when idle.
    virtual int clientCount() const { return 0; }
};

using TransportFactory = std::function<std::unique_ptr<NetTransport>()>;

} // namespace egt::socket
