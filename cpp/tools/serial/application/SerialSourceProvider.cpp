#include "tools/serial/application/SerialSourceProvider.h"

#include <QMutexLocker>

namespace egt::serial {
namespace {
constexpr char kPrefix[] = "serial:";
} // namespace

SerialSourceProvider::SerialSourceProvider(egt::IRawSource *source) : m_source(source) {}

SerialSourceProvider::~SerialSourceProvider()
{
    // Drop our listeners first so a callback racing with destruction sees an
    // empty map, then leave the source. The source's unsubscribe waits for any
    // in-flight dispatch into this object.
    {
        QMutexLocker locker(&m_mutex);
        m_listeners.clear();
        m_subscribed = false;
    }
    if (m_source != nullptr) {
        m_source->unsubscribe(this);
    }
}

QString SerialSourceProvider::idFor(const QString &nativeId)
{
    return nativeId.startsWith(QLatin1String(kPrefix))
        ? nativeId
        : QStringLiteral("%1%2").arg(QLatin1String(kPrefix), nativeId);
}

QString SerialSourceProvider::nativeFor(const QString &sourceId)
{
    return sourceId.startsWith(QLatin1String(kPrefix)) ? sourceId.mid(int(sizeof(kPrefix)) - 1)
                                                       : sourceId;
}

QList<egt::SourceInfo> SerialSourceProvider::sources() const
{
    QList<egt::SourceInfo> result;
    if (m_source == nullptr) {
        return result;
    }
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (session.state == egt::SourceState::Closed) {
            continue;
        }
        egt::SourceInfo info;
        info.id = idFor(session.id);
        info.nativeId = session.id;
        info.kind = egt::SourceKind::Serial;
        info.title = session.endpoint.isEmpty() ? session.id : session.endpoint;
        info.timeBase = egt::SourceTimeBase::Monotonic;
        info.delivery = egt::SourceDelivery::Push;
        info.capabilities = egt::SourceCapability::Read | egt::SourceCapability::Open;
        info.state = session.state;
        info.detail = session.error.isEmpty()
            ? QStringLiteral("%1 @ %2").arg(session.endpoint).arg(session.baudRate)
            : session.error;
        result.append(info);
    }
    return result;
}

bool SerialSourceProvider::subscribe(const QString &sourceId, egt::IRawSourceListener *listener)
{
    if (m_source == nullptr || listener == nullptr) {
        return false;
    }
    const QString nativeId = nativeFor(sourceId);
    bool known = false;
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (session.id == nativeId) {
            // A closed session is not published in sources(); subscribing to
            // it would promise chunks that never arrive.
            known = session.state != egt::SourceState::Closed;
            break;
        }
    }
    if (!known) {
        return false;
    }
    bool needSubscribe = false;
    {
        QMutexLocker locker(&m_mutex);
        QList<egt::IRawSourceListener *> &list = m_listeners[nativeId];
        if (!list.contains(listener)) {
            list.append(listener);
        }
        if (!m_subscribed) {
            m_subscribed = true;
            needSubscribe = true;
        }
    }
    // Subscribe outside the lock: a source callback may already be running and
    // needs only the listener map, which is already populated.
    if (needSubscribe) {
        m_source->subscribe(this);
    }
    return true;
}

void SerialSourceProvider::unsubscribe(const QString &sourceId,
                                       egt::IRawSourceListener *listener)
{
    if (m_source == nullptr || listener == nullptr) {
        return;
    }
    const QString nativeId = nativeFor(sourceId);
    bool needUnsubscribe = false;
    {
        QMutexLocker locker(&m_mutex);
        const auto it = m_listeners.find(nativeId);
        if (it != m_listeners.end()) {
            it->removeAll(listener);
            if (it->isEmpty()) {
                m_listeners.erase(it);
            }
        }
        if (m_listeners.isEmpty() && m_subscribed) {
            m_subscribed = false;
            needUnsubscribe = true;
        }
    }
    // Outside our lock on purpose: the serial service may be dispatching a
    // chunk and holds its own lock meanwhile; taking it here would invert the
    // lock order. Our lock was already released, so no callback can be in
    // flight by the time the source accepts the unsubscribe.
    if (needUnsubscribe) {
        m_source->unsubscribe(this);
    }
}

void SerialSourceProvider::onRawChunk(const egt::RawChunk &chunk)
{
    QMutexLocker locker(&m_mutex);
    const auto it = m_listeners.constFind(chunk.sessionId);
    if (it == m_listeners.constEnd()) {
        return;
    }
    // Forwarding under the lock is what makes unsubscribe wait for in-flight
    // callbacks; listeners must only enqueue and return.
    const QList<egt::IRawSourceListener *> listeners = it.value();
    for (egt::IRawSourceListener *listener : listeners) {
        listener->onRawChunk(chunk);
    }
}

QString SerialSourceProvider::openSource(egt::SourceKind kind, const QString &endpoint,
                                         bool capture, QString *error)
{
    if (kind != egt::SourceKind::Serial) {
        if (error != nullptr) {
            *error = QStringLiteral("串口工具不能打开 %1 源").arg(egt::sourceKindName(kind));
        }
        return {};
    }
    if (m_source == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("串口服务不可用");
        }
        return {};
    }
    egt::SourceOpenRequest request;
    request.endpoint = endpoint;
    request.baudRate = 115200;
    request.capture = capture;
    const QString nativeId = m_source->openSession(request, error);
    return nativeId.isEmpty() ? QString() : idFor(nativeId);
}

bool SerialSourceProvider::isEndpointBusy(const QString &endpoint) const
{
    return m_source != nullptr && m_source->isEndpointBusy(endpoint);
}

} // namespace egt::serial
