#include "tools/socket/infrastructure/qt_transport.h"

#include <QAbstractSocket>
#include <QElapsedTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QUdpSocket>

#include <algorithm>

namespace egt::socket {
namespace {

constexpr qint64 kReceiveBuffer = 65'536;
constexpr int kConnectTimeoutMs = 3'000;
constexpr int kReadBufferBytes = 1024 * 1024;
constexpr int kPerSocketWaitMs = 2;

int toMilliseconds(double timeoutSeconds)
{
    return std::max(0, static_cast<int>(timeoutSeconds * 1000.0));
}

QString formatAddress(const QHostAddress &address, quint16 port)
{
    const QString host = address.toString();
    if (host.contains(QLatin1Char(':'))) {
        return QStringLiteral("[%1]:%2").arg(host).arg(port);
    }
    return QStringLiteral("%1:%2").arg(host).arg(port);
}

/// The address a server/UDP bind may use. Service validation already refused
/// non-loopback hosts; this maps the loopback spellings Qt cannot parse.
QHostAddress bindAddress(const QString &host)
{
    const QString lower = host.toLower();
    if (lower == QStringLiteral("localhost") || lower.endsWith(QStringLiteral(".localhost"))) {
        return QHostAddress(QHostAddress::LocalHost);
    }
    QHostAddress address;
    if (!address.setAddress(host)) {
        throw TransportError(TransportErrorKind::OpenFailed,
                             QStringLiteral("无法解析监听地址：%1").arg(host));
    }
    return address;
}

} // namespace

QtTransport::~QtTransport()
{
    close();
}

void QtTransport::open(NetMode mode, const Endpoint &endpoint)
{
    if (m_closed) {
        throw TransportError(TransportErrorKind::OpenFailed, QStringLiteral("transport is closed"));
    }
    m_mode = mode;
    try {
        switch (mode) {
        case NetMode::TcpClient:
            openClient(endpoint);
            break;
        case NetMode::TcpServer:
            openServer(endpoint);
            break;
        case NetMode::Udp:
            openUdp(endpoint);
            break;
        }
    } catch (...) {
        // close() is idempotent: the runtime also discards a half-open
        // transport after an open failure.
        close();
        throw;
    }
}

void QtTransport::openClient(const Endpoint &endpoint)
{
    m_client = std::make_unique<QTcpSocket>();
    m_client->setReadBufferSize(kReadBufferBytes);
    m_client->connectToHost(endpoint.host(), static_cast<quint16>(endpoint.port()));
    if (!m_client->waitForConnected(kConnectTimeoutMs)) {
        const QString detail = m_client->errorString();
        m_client->abort();
        throw TransportError(TransportErrorKind::OpenFailed, detail);
    }
    m_activeClient = m_client.get();
    m_peerText = formatAddress(m_client->peerAddress(), m_client->peerPort());
}

void QtTransport::openServer(const Endpoint &endpoint)
{
    m_server = std::make_unique<QTcpServer>();
    const QHostAddress address = bindAddress(endpoint.host());
    if (!m_server->listen(address, static_cast<quint16>(endpoint.port()))) {
        throw TransportError(TransportErrorKind::OpenFailed, m_server->errorString());
    }
    m_peerText.reset();
}

void QtTransport::openUdp(const Endpoint &endpoint)
{
    m_udp = std::make_unique<QUdpSocket>();
    const QHostAddress address = bindAddress(endpoint.host());
    if (!m_udp->bind(address, static_cast<quint16>(endpoint.port()))) {
        throw TransportError(TransportErrorKind::OpenFailed, m_udp->errorString());
    }
    m_peerText.reset();
}

std::optional<QString> QtTransport::accept(double timeoutSeconds)
{
    if (!m_server) {
        return std::nullopt;
    }
    const qint64 budget = toMilliseconds(timeoutSeconds);
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        if (m_server->hasPendingConnections()) {
            QTcpSocket *socket = m_server->nextPendingConnection();
            if (socket == nullptr) {
                return std::nullopt;
            }
            socket->setParent(nullptr);
            socket->setReadBufferSize(kReadBufferBytes);
            Client client;
            client.peer = formatAddress(socket->peerAddress(), socket->peerPort());
            client.socket = std::unique_ptr<QTcpSocket>(socket);
            m_clients.push_back(std::move(client));
            m_activeClient = m_clients.back().socket.get();
            m_peerText = m_clients.back().peer;
            m_nextClient = m_clients.size() - 1;
            return m_peerText;
        }
        if (timer.elapsed() >= budget) {
            return std::nullopt;
        }
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(kPerSocketWaitMs,
                                                                    std::max<qint64>(1, budget))));
    }
}

std::optional<ReceiveResult> QtTransport::receive(double timeoutSeconds)
{
    if (!m_mode) {
        return std::nullopt;
    }
    switch (*m_mode) {
    case NetMode::TcpClient:
        return receiveClient(timeoutSeconds);
    case NetMode::TcpServer:
        return receiveServer(timeoutSeconds);
    case NetMode::Udp:
        return receiveUdp(timeoutSeconds);
    }
    return std::nullopt;
}

std::optional<ReceiveResult> QtTransport::receiveClient(double timeoutSeconds)
{
    if (!m_client) {
        return std::nullopt;
    }
    const qint64 budget = toMilliseconds(timeoutSeconds);
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        if (m_client->bytesAvailable() > 0) {
            const QByteArray data = m_client->read(kReceiveBuffer);
            if (!data.isEmpty()) {
                return ReceiveResult{data, std::nullopt};
            }
        }
        if (m_client->state() == QAbstractSocket::UnconnectedState) {
            throw TransportError(TransportErrorKind::PeerClosed,
                                 QStringLiteral("对端已关闭连接：%1")
                                     .arg(m_peerText.value_or(QStringLiteral("对端"))));
        }
        if (m_client->error() != QAbstractSocket::UnknownSocketError
            && m_client->error() != QAbstractSocket::SocketTimeoutError) {
            throw TransportError(TransportErrorKind::ReceiveFailed, m_client->errorString());
        }
        if (timer.elapsed() >= budget) {
            return std::nullopt;
        }
        m_client->waitForReadyRead(kPerSocketWaitMs);
    }
}

std::optional<ReceiveResult> QtTransport::receiveServer(double timeoutSeconds)
{
    if (m_clients.empty()) {
        return std::nullopt;
    }
    const qint64 budget = toMilliseconds(timeoutSeconds);
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        // Buffered data from any client, round-robin so one noisy client does
        // not starve the others.
        for (std::size_t offset = 0; offset < m_clients.size(); ++offset) {
            const std::size_t index = (m_nextClient + offset) % m_clients.size();
            Client &client = m_clients[index];
            if (client.socket->bytesAvailable() <= 0) {
                continue;
            }
            const QByteArray data = client.socket->read(kReceiveBuffer);
            if (data.isEmpty()) {
                continue;
            }
            m_activeClient = client.socket.get();
            m_peerText = client.peer;
            m_nextClient = (index + 1) % m_clients.size();
            return ReceiveResult{data, m_peerText};
        }

        // A client that went away is removed here (its socket lives only in
        // this vector); the runtime decides whether to keep listening.
        for (auto it = m_clients.begin(); it != m_clients.end(); ++it) {
            QTcpSocket *socket = it->socket.get();
            if (socket->state() != QAbstractSocket::UnconnectedState) {
                continue;
            }
            const QString gone = it->peer;
            const bool wasActive = m_activeClient == socket;
            m_clients.erase(it);
            if (wasActive) {
                m_activeClient = nullptr;
            }
            if (m_clients.empty()) {
                m_peerText.reset();
                m_nextClient = 0;
            } else {
                if (m_activeClient == nullptr) {
                    m_activeClient = m_clients.back().socket.get();
                }
                m_peerText = m_clients.back().peer;
                m_nextClient %= m_clients.size();
            }
            throw TransportError(TransportErrorKind::PeerClosed,
                                 QStringLiteral("客户端已断开：%1").arg(gone));
        }

        if (timer.elapsed() >= budget) {
            return std::nullopt;
        }
        for (std::size_t offset = 0; offset < m_clients.size(); ++offset) {
            const std::size_t index = (m_nextClient + offset) % m_clients.size();
            if (m_clients[index].socket->waitForReadyRead(kPerSocketWaitMs)) {
                break;
            }
        }
    }
}

std::optional<ReceiveResult> QtTransport::receiveUdp(double timeoutSeconds)
{
    if (!m_udp) {
        return std::nullopt;
    }
    const qint64 budget = toMilliseconds(timeoutSeconds);
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        while (m_udp->hasPendingDatagrams()) {
            const qint64 size = m_udp->pendingDatagramSize();
            if (size < 0) {
                throw TransportError(TransportErrorKind::ReceiveFailed, m_udp->errorString());
            }
            QByteArray data;
            data.resize(static_cast<qsizetype>(size));
            QHostAddress sender;
            quint16 senderPort = 0;
            const qint64 read =
                m_udp->readDatagram(data.data(), data.size(), &sender, &senderPort);
            if (read < 0) {
                throw TransportError(TransportErrorKind::ReceiveFailed, m_udp->errorString());
            }
            data.truncate(static_cast<qsizetype>(read));
            m_udpPeer = sender;
            m_udpPeerPort = senderPort;
            m_hasUdpPeer = true;
            m_peerText = formatAddress(sender, senderPort);
            return ReceiveResult{data, m_peerText};
        }
        if (m_udp->error() != QAbstractSocket::UnknownSocketError
            && m_udp->error() != QAbstractSocket::SocketTimeoutError) {
            throw TransportError(TransportErrorKind::ReceiveFailed, m_udp->errorString());
        }
        if (timer.elapsed() >= budget) {
            return std::nullopt;
        }
        m_udp->waitForReadyRead(kPerSocketWaitMs);
    }
}

qint64 QtTransport::send(const QByteArray &data)
{
    if (m_mode == NetMode::Udp) {
        if (!m_udp || !m_hasUdpPeer) {
            throw TransportError(TransportErrorKind::NotReady,
                                 QStringLiteral("还没有收到对端数据，UDP 无法确定发送地址"));
        }
        const qint64 written = m_udp->writeDatagram(data, m_udpPeer, m_udpPeerPort);
        if (written < 0) {
            throw TransportError(TransportErrorKind::SendFailed, m_udp->errorString());
        }
        return written;
    }

    QTcpSocket *socket = m_activeClient;
    if (m_mode == NetMode::TcpServer) {
        // The active client may have vanished between two receive polls; fall
        // back to another live accepted client instead of tearing the server
        // down when several are connected.
        if (socket == nullptr || socket->state() != QAbstractSocket::ConnectedState) {
            socket = nullptr;
            for (Client &client : m_clients) {
                if (client.socket->state() == QAbstractSocket::ConnectedState) {
                    m_activeClient = client.socket.get();
                    m_peerText = client.peer;
                    socket = m_activeClient;
                    break;
                }
            }
        }
    } else if (socket == nullptr && m_client) {
        socket = m_client.get();
    }
    if (socket == nullptr || socket->state() != QAbstractSocket::ConnectedState) {
        throw TransportError(TransportErrorKind::NotReady,
                             QStringLiteral("还没有可用的客户端连接"));
    }
    const qint64 written = socket->write(data);
    if (written < 0) {
        throw TransportError(TransportErrorKind::SendFailed, socket->errorString());
    }
    return written;
}

void QtTransport::close()
{
    m_closed = true;
    m_mode.reset();
    m_activeClient = nullptr;
    m_clients.clear();
    m_server.reset();
    m_client.reset();
    m_udp.reset();
    m_peerText.reset();
    m_udpPeer.clear();
    m_udpPeerPort = 0;
    m_hasUdpPeer = false;
    m_nextClient = 0;
}

std::optional<QString> QtTransport::peer() const
{
    return m_peerText;
}

int QtTransport::clientCount() const
{
    if (!m_mode) {
        return 0;
    }
    switch (*m_mode) {
    case NetMode::TcpClient:
        return m_client && m_client->state() == QAbstractSocket::ConnectedState ? 1 : 0;
    case NetMode::TcpServer:
        return static_cast<int>(m_clients.size());
    case NetMode::Udp:
        return 0;
    }
    return 0;
}

TransportFactory qtTransportFactory()
{
    return []() -> std::unique_ptr<NetTransport> { return std::make_unique<QtTransport>(); };
}

} // namespace egt::socket
