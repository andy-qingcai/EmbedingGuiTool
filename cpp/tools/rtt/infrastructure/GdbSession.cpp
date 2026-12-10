#include "infrastructure/GdbSession.h"

#include "domain/RttError.h"

#include <QElapsedTimer>
#include <QTcpSocket>

#include <algorithm>

namespace egt::rtt {

namespace {

QString socketReason(const QTcpSocket &socket)
{
    return socket.errorString();
}

} // namespace

GdbSocketTransport::GdbSocketTransport(std::unique_ptr<QTcpSocket> socket)
    : m_socket(std::move(socket))
{
}

GdbSocketTransport::~GdbSocketTransport()
{
    close();
}

std::unique_ptr<GdbSocketTransport> GdbSocketTransport::connectTo(const QString &host,
                                                                  quint16 port,
                                                                  int connectTimeoutMs)
{
    auto socket = std::make_unique<QTcpSocket>();
    socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    socket->connectToHost(host, port);
    if (!socket->waitForConnected(std::max(connectTimeoutMs, 1))) {
        const QString reason = socketReason(*socket);
        socket->abort();
        throw RttError(RttErrorKind::Connection,
                       QStringLiteral("连接 GDB Server %1:%2 失败：%3").arg(host).arg(port).arg(reason));
    }
    return std::unique_ptr<GdbSocketTransport>(new GdbSocketTransport(std::move(socket)));
}

bool GdbSocketTransport::closed() const
{
    return m_closed;
}

void GdbSocketTransport::write(const QByteArray &data)
{
    if (m_closed) {
        throw RttError(RttErrorKind::RspConnection, QStringLiteral("GDB Server 连接已关闭"));
    }
    const qint64 written = m_socket->write(data);
    if (written != data.size()) {
        throw RttError(RttErrorKind::RspConnection,
                       QStringLiteral("写入 GDB Server 失败：%1").arg(socketReason(*m_socket)));
    }
    m_socket->flush();
}

QByteArray GdbSocketTransport::read(int size, int timeoutMs)
{
    if (m_closed) {
        throw RttError(RttErrorKind::RspConnection, QStringLiteral("GDB Server 连接已关闭"));
    }
    QElapsedTimer timer;
    timer.start();
    while (m_socket->bytesAvailable() == 0) {
        if (m_socket->state() == QAbstractSocket::UnconnectedState) {
            throw RttError(RttErrorKind::RspConnection,
                           QStringLiteral("GDB Server 关闭了连接"));
        }
        const int remaining =
            timeoutMs - static_cast<int>(timer.elapsed());
        if (remaining <= 0) {
            throw RttError(RttErrorKind::RspTimeout,
                           QStringLiteral("等待 GDB Server 回复超时"));
        }
        if (!m_socket->waitForReadyRead(remaining)) {
            if (m_socket->state() == QAbstractSocket::UnconnectedState) {
                throw RttError(RttErrorKind::RspConnection,
                               QStringLiteral("GDB Server 关闭了连接"));
            }
            if (m_socket->error() == QAbstractSocket::SocketTimeoutError) {
                throw RttError(RttErrorKind::RspTimeout,
                               QStringLiteral("等待 GDB Server 回复超时"));
            }
            throw RttError(RttErrorKind::RspConnection,
                           QStringLiteral("读取 GDB Server 失败：%1").arg(socketReason(*m_socket)));
        }
    }
    const QByteArray data = m_socket->read(size);
    if (data.isEmpty() && m_socket->state() == QAbstractSocket::UnconnectedState) {
        throw RttError(RttErrorKind::RspConnection, QStringLiteral("GDB Server 关闭了连接"));
    }
    return data;
}

void GdbSocketTransport::close()
{
    if (m_closed) {
        return;
    }
    m_closed = true;
    if (m_socket) {
        m_socket->abort();
        m_socket->close();
    }
}

// ---- session --------------------------------------------------------------------

GdbRttSession::GdbRttSession(std::unique_ptr<GdbSocketTransport> transport,
                             GdbRspOptions options)
    : m_transport(std::move(transport)), m_client(std::make_unique<GdbRspClient>(*m_transport, options))
{
}

GdbRttSession::~GdbRttSession()
{
    close();
}

std::unique_ptr<GdbRttSession> GdbRttSession::open(const QString &host,
                                                   quint16 port,
                                                   int connectTimeoutMs,
                                                   int timeoutMs,
                                                   int chunkSize)
{
    auto transport = GdbSocketTransport::connectTo(host, port, connectTimeoutMs);
    GdbRspOptions options;
    options.timeoutMs = timeoutMs;
    options.chunkSize = chunkSize;
    auto session = std::unique_ptr<GdbRttSession>(new GdbRttSession(std::move(transport), options));
    try {
        try {
            session->m_client->handshake();
        } catch (const RttError &error) {
            // A server that does not answer qSupported can still serve m/M; the
            // next request will prove otherwise and report it.
            if (error.kind() != RttErrorKind::RspTimeout) {
                throw;
            }
        }
    } catch (...) {
        session->close();
        throw;
    }
    return session;
}

bool GdbRttSession::closed() const
{
    return m_closed;
}

GdbRspClient &GdbRttSession::client()
{
    return *m_client;
}

void GdbRttSession::requireOpen() const
{
    if (m_closed) {
        throw RttError(RttErrorKind::Connection, QStringLiteral("GDB Server 会话已关闭"));
    }
}

QByteArray GdbRttSession::readMemory(quint64 address, int length)
{
    requireOpen();
    return m_client->readMemory(address, length);
}

void GdbRttSession::writeMemory(quint64 address, const QByteArray &data)
{
    requireOpen();
    m_client->writeMemory(address, data);
}

void GdbRttSession::close()
{
    if (m_closed) {
        return;
    }
    m_closed = true;
    m_transport->close();
}

// ---- factory --------------------------------------------------------------------

GdbRttSessionFactory::GdbRttSessionFactory(int connectTimeoutMs, int timeoutMs, int chunkSize)
    : m_connectTimeoutMs(connectTimeoutMs), m_timeoutMs(timeoutMs), m_chunkSize(chunkSize)
{
}

std::unique_ptr<RttSessionPort> GdbRttSessionFactory::open(const QString &host, quint16 port)
{
    return GdbRttSession::open(host, port, m_connectTimeoutMs, m_timeoutMs, m_chunkSize);
}

} // namespace egt::rtt
