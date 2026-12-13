#include "infrastructure/GdbSocket.h"

#include "domain/DebugError.h"

#include <QTcpSocket>

#include <algorithm>

namespace egt::debug {

GdbSocket::GdbSocket(std::unique_ptr<QTcpSocket> socket) : m_socket(std::move(socket))
{
}

GdbSocket::~GdbSocket()
{
    close();
}

std::unique_ptr<GdbSocket> GdbSocket::connectTo(const QString &host, int port, int timeoutMs)
{
    auto socket = std::make_unique<QTcpSocket>();
    socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    socket->connectToHost(host, static_cast<quint16>(port));
    if (!socket->waitForConnected(std::max(timeoutMs, 1))) {
        const QString reason = socket->errorString();
        socket->abort();
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("连接 GDB Server %1:%2 失败：%3")
                             .arg(host)
                             .arg(port)
                             .arg(reason));
    }
    return std::unique_ptr<GdbSocket>(new GdbSocket(std::move(socket)));
}

bool GdbSocket::closed() const
{
    return m_closed;
}

void GdbSocket::write(const QByteArray &data)
{
    if (m_closed) {
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("GDB Server 连接已关闭"));
    }
    const qint64 written = m_socket->write(data);
    if (written != data.size()) {
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("写入 GDB Server 失败：%1").arg(m_socket->errorString()));
    }
    m_socket->flush();
}

bool GdbSocket::waitForData(int timeoutMs)
{
    if (m_closed) {
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("GDB Server 连接已关闭"));
    }
    if (m_socket->bytesAvailable() > 0) {
        return true;
    }
    if (m_socket->state() == QAbstractSocket::UnconnectedState) {
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("GDB Server 关闭了连接"));
    }
    if (!m_socket->waitForReadyRead(std::max(timeoutMs, 1))) {
        if (m_socket->state() == QAbstractSocket::UnconnectedState) {
            throw DebugError(DebugErrorKind::Connection,
                             QStringLiteral("GDB Server 关闭了连接"));
        }
        if (m_socket->error() == QAbstractSocket::SocketTimeoutError) {
            return false;
        }
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("读取 GDB Server 失败：%1").arg(m_socket->errorString()));
    }
    if (m_socket->bytesAvailable() == 0
        && m_socket->state() == QAbstractSocket::UnconnectedState) {
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("GDB Server 关闭了连接"));
    }
    return true;
}

QByteArray GdbSocket::readAvailable()
{
    if (m_closed) {
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("GDB Server 连接已关闭"));
    }
    return m_socket->readAll();
}

void GdbSocket::close()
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

} // namespace egt::debug
