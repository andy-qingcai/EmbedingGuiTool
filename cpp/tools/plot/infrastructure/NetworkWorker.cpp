#include "tools/plot/infrastructure/NetworkWorker.h"

#include <QAbstractSocket>
#include <QTcpSocket>
#include <QUdpSocket>

#include <algorithm>
#include <chrono>

namespace egt::plot {
namespace {

QByteArray stripTelnet(QByteArray &state, const QByteArray &input)
{
    QByteArray out;
    out.reserve(input.size());
    for (char raw : input) {
        const unsigned char byte = static_cast<unsigned char>(raw);
        if (state.isEmpty()) {
            if (byte == 0xFF) {
                state.append(char(1));
            } else {
                out.append(raw);
            }
        } else if (state.size() == 1) {
            if (byte == 0xFF) {
                out.append(char(0xFF));
                state.clear();
            } else if (byte >= 251 && byte <= 254) {
                state.append(char(2));
            } else {
                state.clear();
            }
        } else {
            state.clear();
        }
    }
    return out;
}

bool isTelnet(const QUrl &url)
{
    return url.scheme() == QStringLiteral("telnet");
}
} // namespace

NetworkWorker::NetworkWorker(QString sessionId, QUrl url, QObject *parent)
    : QObject(parent), m_sessionId(std::move(sessionId)), m_url(std::move(url))
{
}

NetworkWorker::~NetworkWorker()
{
    stop();
}

void NetworkWorker::start()
{
    if (!m_url.isValid() || m_url.host().isEmpty() || m_url.port() <= 0) {
        emit opened(false, QStringLiteral("网络端点格式应为 tcp://host:port、telnet://host:port 或 udp://host:port"));
        return;
    }
    if (m_url.scheme() == QStringLiteral("udp")) {
        m_udp = new QUdpSocket(this);
        connect(m_udp, &QUdpSocket::readyRead, this, &NetworkWorker::onReadyRead);
        connect(m_udp, &QUdpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
            onSocketError();
        });
        m_udp->connectToHost(m_url.host(), static_cast<quint16>(m_url.port()));
        m_connected = true;
        emit opened(true, QStringLiteral("UDP 已连接 %1:%2").arg(m_url.host()).arg(m_url.port()));
        return;
    }
    m_tcp = new QTcpSocket(this);
    connect(m_tcp, &QTcpSocket::connected, this, &NetworkWorker::onConnected);
    connect(m_tcp, &QTcpSocket::readyRead, this, &NetworkWorker::onReadyRead);
    connect(m_tcp, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        onSocketError();
    });
    m_tcp->connectToHost(m_url.host(), static_cast<quint16>(m_url.port()));
}

void NetworkWorker::onConnected()
{
    m_connected = true;
    emit opened(true, QStringLiteral("%1 已连接 %2:%3")
                          .arg(m_url.scheme(), m_url.host())
                          .arg(m_url.port()));
}

void NetworkWorker::onReadyRead()
{
    QByteArray bytes;
    if (m_tcp != nullptr) {
        bytes = m_tcp->readAll();
    } else if (m_udp != nullptr) {
        while (m_udp->hasPendingDatagrams()) {
            QByteArray datagram;
            datagram.resize(static_cast<int>(m_udp->pendingDatagramSize()));
            m_udp->readDatagram(datagram.data(), datagram.size());
            bytes.append(datagram);
        }
    }
    if (isTelnet(m_url) && !bytes.isEmpty()) {
        bytes = stripTelnet(m_telnetState, bytes);
    }
    emitChunk(bytes);
}

void NetworkWorker::emitChunk(const QByteArray &bytes)
{
    if (bytes.isEmpty()) {
        return;
    }
    egt::RawChunk chunk;
    chunk.sessionId = m_sessionId;
    chunk.sequence = m_sequence++;
    chunk.monotonicNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    chunk.bytes = bytes;
    emit rawChunk(chunk);
}

void NetworkWorker::write(const QByteArray &bytes)
{
    if (bytes.isEmpty()) {
        return;
    }
    if (m_tcp != nullptr && m_tcp->state() == QAbstractSocket::ConnectedState) {
        m_tcp->write(bytes);
        m_tcp->flush();
    } else if (m_udp != nullptr) {
        m_udp->write(bytes);
        m_udp->flush();
    }
}

void NetworkWorker::onSocketError()
{
    if (m_closedEmitted) {
        return;
    }
    const QString message = m_tcp != nullptr ? m_tcp->errorString()
                                             : (m_udp != nullptr ? m_udp->errorString()
                                                                 : QStringLiteral("网络错误"));
    if (!m_connected) {
        emit opened(false, message);
    } else {
        emit failure(message);
    }
}

void NetworkWorker::stop()
{
    if (m_closedEmitted) {
        return;
    }
    m_closedEmitted = true;
    m_connected = false;
    if (m_tcp != nullptr) {
        m_tcp->abort();
        m_tcp->deleteLater();
        m_tcp = nullptr;
    }
    if (m_udp != nullptr) {
        m_udp->abort();
        m_udp->deleteLater();
        m_udp = nullptr;
    }
    emit closed();
}

} // namespace egt::plot
