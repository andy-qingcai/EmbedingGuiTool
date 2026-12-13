#pragma once

#include <QByteArray>
#include <QString>

#include <memory>

class QTcpSocket;

namespace egt::debug {

/// One TCP socket to a GDB Server, owned by the debug-worker thread.
/// The tool connects to a server the user already runs; it never claims the
/// USB/J-Link/CMSIS-DAP probe itself.
class GdbSocket {
public:
    ~GdbSocket();

    /// Connect; a refusal is a Chinese, typed DebugError(Connection).
    static std::unique_ptr<GdbSocket> connectTo(const QString &host, int port,
                                                int timeoutMs = 3000);

    void write(const QByteArray &data);
    /// Wait for at least one byte: true when readable, false on timeout.
    /// Throws DebugError(Connection) when the peer closed the socket.
    bool waitForData(int timeoutMs);
    QByteArray readAvailable();
    void close();

    bool closed() const;

private:
    explicit GdbSocket(std::unique_ptr<QTcpSocket> socket);

    std::unique_ptr<QTcpSocket> m_socket;
    bool m_closed = false;
};

} // namespace egt::debug
