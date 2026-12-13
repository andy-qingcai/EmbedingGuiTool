#include "tools/imu/infrastructure/SerialSourceTransport.h"

#include <QMutexLocker>

namespace egt::imu::infrastructure {
namespace {

bool isAttachable(egt::SourceState state)
{
    return state == egt::SourceState::Open || state == egt::SourceState::Opening;
}

QString sessionLabel(const egt::SourceSessionInfo &session)
{
    if (session.endpoint.isEmpty()) {
        return session.id;
    }
    return QStringLiteral("%1 @ %2 baud").arg(session.endpoint).arg(session.baudRate);
}

} // namespace

SerialSourceTransport::SerialSourceTransport(egt::IRawSource *source) : m_source(source) {}

SerialSourceTransport::~SerialSourceTransport()
{
    detach();
}

QList<application::SourceChoice> SerialSourceTransport::choices() const
{
    QList<application::SourceChoice> result;
    if (m_source == nullptr) {
        return result;
    }
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (!isAttachable(session.state)) {
            continue;
        }
        application::SourceChoice choice;
        choice.id = session.id;
        choice.label = sessionLabel(session);
        choice.baudRate = session.baudRate;
        choice.open = true;
        result.append(choice);
    }
    return result;
}

QString SerialSourceTransport::activeLabel() const
{
    QMutexLocker locker(&m_mutex);
    return m_label;
}

bool SerialSourceTransport::attach(const QString &choiceId, QString *error)
{
    if (m_source == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("串口服务不可用");
        }
        return false;
    }
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (session.id != choiceId) {
            continue;
        }
        if (!isAttachable(session.state)) {
            if (error != nullptr) {
                *error = QStringLiteral("会话 %1 当前不可接入").arg(choiceId);
            }
            return false;
        }
        return attachId(session.id, sessionLabel(session), false, error);
    }
    if (error != nullptr) {
        *error = QStringLiteral("找不到已打开的串口会话 %1").arg(choiceId);
    }
    return false;
}

bool SerialSourceTransport::isEndpointBusy(const QString &endpoint) const
{
    return m_source != nullptr && m_source->isEndpointBusy(endpoint);
}

QString SerialSourceTransport::openAndAttach(const QString &endpoint, int baudRate, bool capture,
                                             QString *error)
{
    if (m_source == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("串口服务不可用");
        }
        return {};
    }
    if (endpoint.trimmed().isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("串口端点不能为空");
        }
        return {};
    }
    if (baudRate <= 0) {
        if (error != nullptr) {
            *error = QStringLiteral("波特率必须大于 0");
        }
        return {};
    }

    detach();

    egt::SourceOpenRequest request;
    request.endpoint = endpoint.trimmed();
    request.baudRate = baudRate;
    request.capture = capture;
    QString openError;
    const QString sessionId = m_source->openSession(request, &openError);
    if (sessionId.isEmpty()) {
        if (error != nullptr) {
            *error = openError.isEmpty() ? QStringLiteral("打开串口失败") : openError;
        }
        return {};
    }
    if (!attachId(sessionId, QStringLiteral("%1 @ %2 baud").arg(request.endpoint).arg(baudRate),
                  true, error)) {
        // The session was opened by this call; do not leak it.
        m_source->closeSession(sessionId);
        return {};
    }
    return sessionId;
}

bool SerialSourceTransport::attachId(const QString &sessionId, const QString &label, bool owned,
                                     QString *error)
{
    detach();
    {
        QMutexLocker locker(&m_mutex);
        m_sessionId = sessionId;
        m_label = label;
        m_owned = owned;
    }
    subscribeSource();
    if (!m_subscribed) {
        {
            QMutexLocker locker(&m_mutex);
            m_sessionId.clear();
            m_label.clear();
            m_owned = false;
        }
        if (error != nullptr) {
            *error = QStringLiteral("订阅串口会话失败");
        }
        return false;
    }
    return true;
}

void SerialSourceTransport::subscribeSource()
{
    if (m_source != nullptr && !m_subscribed) {
        m_source->subscribe(this);
        m_subscribed = true;
    }
}

void SerialSourceTransport::unsubscribeSource()
{
    if (m_source != nullptr && m_subscribed) {
        // IRawSource guarantees no callback is in flight after this returns.
        m_source->unsubscribe(this);
        m_subscribed = false;
    }
}

void SerialSourceTransport::detach()
{
    QString ownedSession;
    {
        QMutexLocker locker(&m_mutex);
        if (m_owned) {
            ownedSession = m_sessionId;
        }
        m_sessionId.clear();
        m_label.clear();
        m_owned = false;
    }
    unsubscribeSource();
    if (!ownedSession.isEmpty() && m_source != nullptr) {
        m_source->closeSession(ownedSession);
    }
}

qint64 SerialSourceTransport::send(const QByteArray &bytes, QString *error)
{
    if (m_source == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("串口服务不可用");
        }
        return -1;
    }
    QString sessionId;
    {
        QMutexLocker locker(&m_mutex);
        sessionId = m_sessionId;
    }
    if (sessionId.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("尚未接入串口会话");
        }
        return -1;
    }
    QString sendError;
    const qint64 written = m_source->send(sessionId, bytes, &sendError);
    if (written < 0 && error != nullptr) {
        *error = sendError.isEmpty() ? QStringLiteral("发送失败") : sendError;
    }
    return written;
}

void SerialSourceTransport::setListener(Listener *listener)
{
    QMutexLocker locker(&m_mutex);
    m_listener = listener;
}

void SerialSourceTransport::onRawChunk(const egt::RawChunk &chunk)
{
    Listener *listener = nullptr;
    QByteArray bytes;
    {
        QMutexLocker locker(&m_mutex);
        if (chunk.sessionId.isEmpty() || chunk.sessionId != m_sessionId || m_listener == nullptr
            || chunk.bytes.isEmpty()) {
            return;
        }
        listener = m_listener;
        bytes = chunk.bytes;
    }
    listener->onSourceBytes(bytes);
}

} // namespace egt::imu::infrastructure
