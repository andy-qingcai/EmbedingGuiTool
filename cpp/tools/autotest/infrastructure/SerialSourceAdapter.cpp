#include "tools/autotest/infrastructure/SerialSourceAdapter.h"

#include "tools/autotest/domain/Errors.h"

#include <QDateTime>
#include <QMutexLocker>

namespace egt::autotest {

SerialSourceAdapter::SerialSourceAdapter(egt::IRawSource *source, QString toolName)
    : m_source(source), m_toolName(std::move(toolName))
{
}

SerialSourceAdapter::~SerialSourceAdapter()
{
    shutdown();
}

QList<SourceChoice> SerialSourceAdapter::sessions()
{
    QList<SourceChoice> choices;
    if (m_source == nullptr) {
        return choices;
    }
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (session.state != egt::SourceState::Opening
            && session.state != egt::SourceState::Open) {
            continue;
        }
        SourceChoice choice;
        choice.sessionId = session.id;
        choice.label = session.endpoint.isEmpty() ? session.id : session.endpoint;
        choice.isOpen = session.state == egt::SourceState::Open;
        choices.append(choice);
    }
    return choices;
}

bool SerialSourceAdapter::isEndpointBusy(const QString &endpoint)
{
    return m_source != nullptr && m_source->isEndpointBusy(endpoint);
}

QString SerialSourceAdapter::open(const QString &endpoint, int baudRate,
                                  const QString &label)
{
    Q_UNUSED(label);
    if (m_source == nullptr) {
        throw SourceError(QStringLiteral("串口服务不可用"));
    }
    egt::SourceOpenRequest request;
    request.endpoint = endpoint;
    request.baudRate = baudRate;
    request.capture = true;
    QString error;
    const QString sessionId = m_source->openSession(request, &error);
    if (sessionId.isEmpty()) {
        throw SourceError(error.isEmpty() ? QStringLiteral("打开串口失败") : error);
    }
    return sessionId;
}

void SerialSourceAdapter::close(const QString &sessionId)
{
    if (m_source != nullptr) {
        m_source->closeSession(sessionId);
    }
}

int SerialSourceAdapter::send(const QString &sessionId, const QByteArray &payload)
{
    if (m_source == nullptr) {
        throw SourceError(QStringLiteral("串口服务不可用"));
    }
    QString error;
    const qint64 written = m_source->send(sessionId, payload, &error);
    if (written < 0) {
        throw SourceError(error.isEmpty() ? QStringLiteral("发送失败") : error);
    }
    return static_cast<int>(written);
}

void SerialSourceAdapter::subscribe(SerialEventListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    bool needSubscribe = false;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_listeners.contains(listener)) {
            m_listeners.append(listener);
        }
        if (!m_subscribed) {
            m_subscribed = true;
            needSubscribe = true;
        }
    }
    // Subscribe outside the adapter lock: a source callback may already be
    // running and only needs the listener list, which is already populated.
    if (needSubscribe && m_source != nullptr) {
        m_source->subscribe(this);
    }
}

void SerialSourceAdapter::unsubscribe(SerialEventListener *listener)
{
    bool needUnsubscribe = false;
    {
        QMutexLocker locker(&m_mutex);
        m_listeners.removeAll(listener);
        if (m_listeners.isEmpty() && m_subscribed) {
            m_subscribed = false;
            needUnsubscribe = true;
        }
    }
    if (needUnsubscribe && m_source != nullptr) {
        m_source->unsubscribe(this);
    }
}

void SerialSourceAdapter::shutdown()
{
    bool subscribed = false;
    {
        QMutexLocker locker(&m_mutex);
        m_listeners.clear();
        subscribed = m_subscribed;
        m_subscribed = false;
    }
    if (subscribed && m_source != nullptr) {
        m_source->unsubscribe(this);
    }
}

void SerialSourceAdapter::onRawChunk(const egt::RawChunk &chunk)
{
    if (chunk.bytes.isEmpty()) {
        return;
    }
    QList<SerialEventListener *> listeners;
    {
        QMutexLocker locker(&m_mutex);
        listeners = m_listeners;
    }
    SerialEvent event;
    event.sessionId = chunk.sessionId;
    event.direction = SerialDirection::Rx;
    event.data = chunk.bytes;
    event.wallNs = QDateTime::currentMSecsSinceEpoch() * 1000000LL;
    for (SerialEventListener *listener : listeners) {
        listener->onSerialEvent(event);
    }
}

} // namespace egt::autotest
