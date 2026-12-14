#include "tools/modbus/infrastructure/tcp_transport.h"

#include <QAbstractSocket>
#include <QElapsedTimer>
#include <QTcpSocket>

#include <algorithm>

namespace egt::modbus {
namespace {

constexpr int kConnectTimeoutMs = 3'000;
constexpr qint64 kReadChunk = 65'536;
constexpr int kReadBufferBytes = 1'024 * 1'024;
constexpr int kWaitSliceMs = 5;

int toMilliseconds(double timeoutSeconds)
{
    return std::max(0, static_cast<int>(timeoutSeconds * 1000.0));
}

QString formatEndpoint(const QString &host, int port)
{
    if (host.contains(QLatin1Char(':'))) {
        return QStringLiteral("[%1]:%2").arg(host).arg(port);
    }
    return QStringLiteral("%1:%2").arg(host).arg(port);
}

} // namespace

TcpModbusTransport::TcpModbusTransport() = default;

TcpModbusTransport::~TcpModbusTransport()
{
    close();
}

void TcpModbusTransport::open(const ModbusConnectionConfig &config)
{
    if (config.mode != ModbusMode::Tcp) {
        throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                   QStringLiteral("TCP transport 收到 RTU 配置"));
    }
    if (m_socket) {
        throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                   QStringLiteral("TCP 连接已经打开"));
    }
    m_socket = std::make_unique<QTcpSocket>();
    m_socket->setReadBufferSize(kReadBufferBytes);
    m_description = formatEndpoint(config.host, config.port);
    m_socket->connectToHost(config.host, static_cast<quint16>(config.port));
    if (!m_socket->waitForConnected(kConnectTimeoutMs)) {
        const QString detail = m_socket->errorString();
        m_socket->abort();
        m_socket.reset();
        throw ModbusTransportError(TransportErrorKind::OpenFailed, detail);
    }
}

void TcpModbusTransport::close()
{
    if (!m_socket) {
        return;
    }
    m_socket->abort();
    m_socket.reset();
    m_description.clear();
}

std::optional<QByteArray> TcpModbusTransport::receive(double timeoutSeconds)
{
    if (!m_socket) {
        return std::nullopt;
    }
    const qint64 budget = toMilliseconds(timeoutSeconds);
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        if (m_socket->bytesAvailable() > 0) {
            const QByteArray data = m_socket->read(kReadChunk);
            if (!data.isEmpty()) {
                return data;
            }
        }
        if (m_socket->state() == QAbstractSocket::UnconnectedState) {
            throw ModbusTransportError(TransportErrorKind::PeerClosed,
                                       QStringLiteral("对端已关闭连接：%1").arg(m_description));
        }
        if (m_socket->error() != QAbstractSocket::UnknownSocketError
            && m_socket->error() != QAbstractSocket::SocketTimeoutError) {
            throw ModbusTransportError(TransportErrorKind::ReceiveFailed,
                                       m_socket->errorString());
        }
        if (timer.elapsed() >= budget) {
            return std::nullopt;
        }
        m_socket->waitForReadyRead(kWaitSliceMs);
    }
}

void TcpModbusTransport::send(const QByteArray &frame)
{
    if (!isOpen()) {
        throw ModbusTransportError(TransportErrorKind::NotReady,
                                   QStringLiteral("TCP 尚未连接"));
    }
    const qint64 written = m_socket->write(frame);
    if (written < 0) {
        throw ModbusTransportError(TransportErrorKind::SendFailed, m_socket->errorString());
    }
    if (written != frame.size()) {
        throw ModbusTransportError(
            TransportErrorKind::SendFailed,
            QStringLiteral("只写入 %1/%2 字节").arg(written).arg(frame.size()));
    }
    m_socket->flush();
}

bool TcpModbusTransport::isOpen() const
{
    return m_socket && m_socket->state() == QAbstractSocket::ConnectedState;
}

QString TcpModbusTransport::description() const
{
    return m_description;
}

} // namespace egt::modbus
