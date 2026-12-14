#include "tools/modbus/infrastructure/rtu_transport.h"

#include "tools/modbus/application/messages.h"

#include <QDateTime>
#include <QMutexLocker>

#include <algorithm>

namespace egt::modbus {
namespace {

bool attachable(egt::SourceState state)
{
    return state == egt::SourceState::Opening || state == egt::SourceState::Open;
}

QString sessionLabel(const egt::SourceSessionInfo &session)
{
    if (session.endpoint.isEmpty()) {
        return session.id;
    }
    return QStringLiteral("%1 @ %2 baud").arg(session.endpoint).arg(session.baudRate);
}

int toMilliseconds(double timeoutSeconds)
{
    return std::max(0, static_cast<int>(timeoutSeconds * 1000.0));
}

} // namespace

RtuLink::RtuLink(egt::IRawSource *source) : m_source(source)
{
    if (m_source != nullptr) {
        m_source->subscribe(this);
        m_subscribed = true;
    }
}

RtuLink::~RtuLink()
{
    if (m_source != nullptr && m_subscribed) {
        m_source->unsubscribe(this);
        m_subscribed = false;
    }
}

void RtuLink::setFilter(const QString &sessionId)
{
    {
        QMutexLocker locker(&m_mutex);
        if (m_sessionId != sessionId) {
            m_bytes.clear();
        }
        m_sessionId = sessionId;
    }
    m_wait.wakeAll();
}

QString RtuLink::filter() const
{
    QMutexLocker locker(&m_mutex);
    return m_sessionId;
}

std::optional<QByteArray> RtuLink::takeBytes(double timeoutSeconds)
{
    const unsigned long timeoutMs =
        static_cast<unsigned long>(std::max(0, toMilliseconds(timeoutSeconds)));
    QMutexLocker locker(&m_mutex);
    if (m_bytes.isEmpty()) {
        m_wait.wait(&m_mutex, timeoutMs);
    }
    if (m_bytes.isEmpty()) {
        return std::nullopt;
    }
    QByteArray bytes;
    bytes.swap(m_bytes);
    return bytes;
}

void RtuLink::clear()
{
    QMutexLocker locker(&m_mutex);
    m_bytes.clear();
}

quint64 RtuLink::droppedBytes() const
{
    QMutexLocker locker(&m_mutex);
    return m_droppedBytes;
}

void RtuLink::onRawChunk(const egt::RawChunk &chunk)
{
    if (chunk.bytes.isEmpty()) {
        return;
    }
    {
        QMutexLocker locker(&m_mutex);
        if (m_sessionId.isEmpty() || chunk.sessionId != m_sessionId) {
            return;
        }
        if (chunk.bytes.size() >= MaxPendingBytes) {
            const int drop = static_cast<int>(chunk.bytes.size()) - MaxPendingBytes;
            m_droppedBytes += static_cast<quint64>(m_bytes.size() + drop);
            m_bytes = chunk.bytes.right(MaxPendingBytes);
        } else {
            if (m_bytes.size() + chunk.bytes.size() > MaxPendingBytes) {
                const int excess =
                    static_cast<int>(m_bytes.size() + chunk.bytes.size()) - MaxPendingBytes;
                m_bytes.remove(0, excess);
                m_droppedBytes += static_cast<quint64>(excess);
            }
            m_bytes.append(chunk.bytes);
        }
    }
    m_wait.wakeAll();
}

RtuModbusTransport::RtuModbusTransport(std::shared_ptr<RtuLink> link) : m_link(std::move(link))
{
    if (!m_link) {
        throw std::invalid_argument("RTU transport needs a link");
    }
}

RtuModbusTransport::~RtuModbusTransport()
{
    close();
}

void RtuModbusTransport::open(const ModbusConnectionConfig &config)
{
    if (config.mode != ModbusMode::Rtu) {
        throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                   QStringLiteral("RTU transport 收到 TCP 配置"));
    }
    if (m_open) {
        throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                   QStringLiteral("RTU 连接已经打开"));
    }
    egt::IRawSource *source = m_link->source();
    if (source == nullptr) {
        throw ModbusTransportError(TransportErrorKind::OpenFailed, messages::rtuNoSource());
    }

    QString sessionId = config.sessionId.trimmed();
    bool owned = false;
    QString description;
    if (!sessionId.isEmpty()) {
        bool found = false;
        const QList<egt::SourceSessionInfo> sessions = source->sourceSessions();
        for (const egt::SourceSessionInfo &session : sessions) {
            if (session.id != sessionId) {
                continue;
            }
            if (!attachable(session.state)) {
                throw ModbusTransportError(
                    TransportErrorKind::OpenFailed,
                    QStringLiteral("串口会话 %1 当前不可接入").arg(sessionId));
            }
            description = QStringLiteral("RTU %1").arg(sessionLabel(session));
            found = true;
            break;
        }
        if (!found) {
            throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                       messages::serialSessionMissing(sessionId));
        }
    } else {
        const QString endpoint = config.endpoint.trimmed();
        if (endpoint.isEmpty()) {
            throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                       QStringLiteral("RTU 需要串口端点或已有会话"));
        }
        egt::SourceOpenRequest request;
        request.endpoint = endpoint;
        request.baudRate = config.baudRate;
        // Capturing raw bytes matches the serial tool's default for sessions it
        // opens on a consumer's behalf.
        request.capture = true;
        QString error;
        sessionId = source->openSession(request, &error);
        if (sessionId.isEmpty()) {
            throw ModbusTransportError(
                TransportErrorKind::OpenFailed,
                messages::serialOpenFailed(endpoint,
                                           error.isEmpty() ? QStringLiteral("未知错误") : error));
        }
        owned = true;
        description =
            QStringLiteral("RTU %1 @ %2 baud").arg(endpoint).arg(config.baudRate);
    }

    m_link->clear();
    m_link->setFilter(sessionId);
    m_sessionId = sessionId;
    m_owned = owned;
    m_description = description;
    m_open = true;
    m_lastSessionCheckMs = QDateTime::currentMSecsSinceEpoch();
}

void RtuModbusTransport::close()
{
    if (!m_open) {
        return;
    }
    m_open = false;
    m_link->setFilter(QString());
    m_link->clear();
    const QString ownedSession = m_owned ? m_sessionId : QString();
    m_sessionId.clear();
    m_owned = false;
    m_description.clear();
    if (!ownedSession.isEmpty() && m_link->source() != nullptr) {
        m_link->source()->closeSession(ownedSession);
    }
}

std::optional<QByteArray> RtuModbusTransport::receive(double timeoutSeconds)
{
    if (!m_open) {
        return std::nullopt;
    }
    verifySession();
    return m_link->takeBytes(timeoutSeconds);
}

void RtuModbusTransport::send(const QByteArray &frame)
{
    if (!m_open || m_sessionId.isEmpty()) {
        throw ModbusTransportError(TransportErrorKind::NotReady,
                                   QStringLiteral("RTU 尚未接入串口会话"));
    }
    egt::IRawSource *source = m_link->source();
    if (source == nullptr) {
        throw ModbusTransportError(TransportErrorKind::NotReady, messages::rtuNoSource());
    }
    QString error;
    const qint64 written = source->send(m_sessionId, frame, &error);
    if (written < 0) {
        throw ModbusTransportError(TransportErrorKind::SendFailed,
                                   error.isEmpty() ? QStringLiteral("发送失败") : error);
    }
    if (written != frame.size()) {
        throw ModbusTransportError(
            TransportErrorKind::SendFailed,
            QStringLiteral("只写入 %1/%2 字节").arg(written).arg(frame.size()));
    }
}

bool RtuModbusTransport::isOpen() const
{
    return m_open;
}

QString RtuModbusTransport::description() const
{
    return m_description;
}

void RtuModbusTransport::verifySession()
{
    egt::IRawSource *source = m_link->source();
    if (source == nullptr || m_sessionId.isEmpty()) {
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastSessionCheckMs < 1000) {
        return;
    }
    m_lastSessionCheckMs = now;
    const QList<egt::SourceSessionInfo> sessions = source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (session.id == m_sessionId) {
            if (attachable(session.state)) {
                return;
            }
            throw ModbusTransportError(TransportErrorKind::PeerClosed,
                                       QStringLiteral("串口会话 %1 已关闭").arg(m_sessionId));
        }
    }
    throw ModbusTransportError(TransportErrorKind::PeerClosed,
                               QStringLiteral("串口会话 %1 已消失").arg(m_sessionId));
}

} // namespace egt::modbus
