#pragma once

#include "tools/socket/application/ports.h"

#include <QByteArray>
#include <QHostAddress>
#include <QString>

#include <memory>
#include <optional>
#include <vector>

class QTcpServer;
class QTcpSocket;
class QUdpSocket;

namespace egt::socket {

/// A NetTransport on QTcpSocket / QTcpServer / QUdpSocket.
///
/// One transport owns the sockets of one session:
///  * TCP client - one connected socket.
///  * TCP server - a listening socket plus every accepted client; each client
///    has its own socket, so several clients stay connected at once. `send`
///    targets the client that was last accepted or last delivered data; when
///    that client leaves, the next one becomes active and the listener keeps
///    running.
///  * UDP - one bound datagram socket; replies go to the peer that last sent a
///    datagram.
///
/// Every blocking wait has a timeout so the worker thread can react to a
/// disconnect command promptly. Nothing here opens, binds or connects until
/// `open` is called by the worker, and the worker only calls it after the user
/// asked for it. All methods run on the worker thread.
class QtTransport final : public NetTransport {
public:
    QtTransport() = default;
    ~QtTransport() override;

    QtTransport(const QtTransport &) = delete;
    QtTransport &operator=(const QtTransport &) = delete;

    void open(NetMode mode, const Endpoint &endpoint) override;
    std::optional<QString> accept(double timeoutSeconds) override;
    std::optional<ReceiveResult> receive(double timeoutSeconds) override;
    qint64 send(const QByteArray &data) override;
    void close() override;
    std::optional<QString> peer() const override;
    int clientCount() const override;

private:
    struct Client {
        std::unique_ptr<QTcpSocket> socket;
        QString peer;
    };

    void openClient(const Endpoint &endpoint);
    void openServer(const Endpoint &endpoint);
    void openUdp(const Endpoint &endpoint);

    std::optional<ReceiveResult> receiveClient(double timeoutSeconds);
    std::optional<ReceiveResult> receiveServer(double timeoutSeconds);
    std::optional<ReceiveResult> receiveUdp(double timeoutSeconds);

    std::optional<NetMode> m_mode;
    std::unique_ptr<QTcpSocket> m_client;
    std::unique_ptr<QTcpServer> m_server;
    std::vector<Client> m_clients;
    QTcpSocket *m_activeClient = nullptr;
    std::unique_ptr<QUdpSocket> m_udp;
    QHostAddress m_udpPeer;
    quint16 m_udpPeerPort = 0;
    bool m_hasUdpPeer = false;
    std::optional<QString> m_peerText;
    std::size_t m_nextClient = 0;
    bool m_closed = false;
};

/// Factory used by the composition root: one QtTransport per session.
TransportFactory qtTransportFactory();

} // namespace egt::socket
