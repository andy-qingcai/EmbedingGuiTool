#include "tools/blebridge/infrastructure/SerialSourceTransport.h"

#include "tools/blebridge/application/BleBridgeMessages.h"

#include <QMutexLocker>

#include <algorithm>

namespace egt::blebridge {
namespace {

constexpr int kMaxQueuedChunks = 256;
constexpr int kMaxQueuedBytes = 1 << 20; // 1 MiB

} // namespace

SerialSourceTransport::SerialSourceTransport(egt::IRawSource *source)
    : m_source(source)
{
}

SerialSourceTransport::~SerialSourceTransport()
{
    detach();
}

bool SerialSourceTransport::available() const
{
    return m_source != nullptr;
}

QList<BridgeSession> SerialSourceTransport::sessions() const
{
    QList<BridgeSession> result;
    if (m_source == nullptr) {
        return result;
    }
    for (const egt::SourceSessionInfo &info : m_source->sourceSessions()) {
        BridgeSession session;
        session.id = info.id;
        session.endpoint = info.endpoint;
        session.baudRate = info.baudRate;
        session.error = info.error;
        switch (info.state) {
        case egt::SourceState::Open:
            session.open = true;
            break;
        case egt::SourceState::Opening:
            session.opening = true;
            break;
        case egt::SourceState::Closing:
        case egt::SourceState::Closed:
        case egt::SourceState::Error:
            break;
        }
        result.append(session);
    }
    return result;
}

bool SerialSourceTransport::attach(const QString &sessionId, QString *error)
{
    if (m_source == nullptr) {
        if (error != nullptr) {
            *error = messages::transportUnavailable();
        }
        return false;
    }
    if (sessionId.isEmpty()) {
        if (error != nullptr) {
            *error = messages::sessionRequired();
        }
        return false;
    }
    {
        QMutexLocker locker(&m_mutex);
        if (m_subscribed && m_sessionId == sessionId) {
            return true;
        }
    }
    if (isAttached()) {
        detach();
    }

    bool known = false;
    bool usable = false;
    for (const BridgeSession &session : sessions()) {
        if (session.id != sessionId) {
            continue;
        }
        known = true;
        usable = session.open || session.opening;
        break;
    }
    if (!known) {
        if (error != nullptr) {
            *error = messages::sessionNotFound(sessionId);
        }
        return false;
    }
    if (!usable) {
        if (error != nullptr) {
            *error = messages::sessionNotOpen(sessionId);
        }
        return false;
    }

    {
        QMutexLocker locker(&m_mutex);
        m_sessionId = sessionId;
        m_queue.clear();
        m_queuedBytes = 0;
        m_droppedBytes = 0;
        m_sessionAlive = true;
    }
    // Subscribe outside the mutex: the source may call back immediately and the
    // callback takes this mutex.
    m_source->subscribe(this);
    {
        QMutexLocker locker(&m_mutex);
        m_subscribed = true;
    }
    return true;
}

void SerialSourceTransport::detach()
{
    bool subscribed = false;
    {
        QMutexLocker locker(&m_mutex);
        subscribed = m_subscribed;
        m_subscribed = false;
    }
    if (m_source != nullptr && subscribed) {
        // Returns only after no callback is in flight for this listener.
        m_source->unsubscribe(this);
    }
    QMutexLocker locker(&m_mutex);
    m_sessionId.clear();
    m_queue.clear();
    m_queuedBytes = 0;
    m_sessionAlive = false;
}

QString SerialSourceTransport::openSession(const QString &endpoint, int baudRate, QString *error)
{
    if (m_source == nullptr) {
        if (error != nullptr) {
            *error = messages::transportUnavailable();
        }
        return {};
    }
    egt::SourceOpenRequest request;
    request.endpoint = endpoint;
    request.baudRate = baudRate;
    // Protocol bytes always land on disk with the session's default capture.
    request.capture = true;
    return m_source->openSession(request, error);
}

void SerialSourceTransport::closeSession(const QString &sessionId)
{
    if (m_source == nullptr || sessionId.isEmpty()) {
        return;
    }
    m_source->closeSession(sessionId);
}

bool SerialSourceTransport::isAttached() const
{
    QMutexLocker locker(&m_mutex);
    return m_subscribed && !m_sessionId.isEmpty();
}

QString SerialSourceTransport::attachedSession() const
{
    QMutexLocker locker(&m_mutex);
    return m_sessionId;
}

bool SerialSourceTransport::sessionAlive() const
{
    QMutexLocker locker(&m_mutex);
    return m_sessionAlive;
}

qint64 SerialSourceTransport::send(const QByteArray &bytes, QString *error)
{
    if (m_source == nullptr) {
        if (error != nullptr) {
            *error = messages::transportUnavailable();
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
            *error = messages::notAttached();
        }
        return -1;
    }
    return m_source->send(sessionId, bytes, error);
}

void SerialSourceTransport::drain(QVector<QByteArray> *chunks)
{
    if (chunks == nullptr) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    while (!m_queue.isEmpty()) {
        chunks->append(m_queue.dequeue());
    }
    m_queuedBytes = 0;
}

quint64 SerialSourceTransport::droppedBytes() const
{
    QMutexLocker locker(&m_mutex);
    return m_droppedBytes;
}

int SerialSourceTransport::queuedChunks() const
{
    QMutexLocker locker(&m_mutex);
    return int(m_queue.size());
}

void SerialSourceTransport::onRawChunk(const egt::RawChunk &chunk)
{
    if (chunk.bytes.isEmpty()) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    if (m_sessionId.isEmpty() || chunk.sessionId != m_sessionId) {
        return;
    }
    const int incoming = chunk.bytes.size();
    while (!m_queue.isEmpty()
           && (int(m_queue.size()) >= kMaxQueuedChunks
               || m_queuedBytes + incoming > kMaxQueuedBytes)) {
        m_droppedBytes += static_cast<quint64>(m_queue.head().size());
        m_queuedBytes -= m_queue.dequeue().size();
    }
    if (incoming > kMaxQueuedBytes) {
        m_droppedBytes += static_cast<quint64>(incoming);
        return;
    }
    m_queue.enqueue(chunk.bytes);
    m_queuedBytes += incoming;
    m_sessionAlive = true;
}

void SerialSourceTransport::onSourceSessions(const QList<egt::SourceSessionInfo> &sessions)
{
    QMutexLocker locker(&m_mutex);
    if (m_sessionId.isEmpty()) {
        return;
    }
    for (const egt::SourceSessionInfo &info : sessions) {
        if (info.id != m_sessionId) {
            continue;
        }
        m_sessionAlive = info.state != egt::SourceState::Closed
            && info.state != egt::SourceState::Error;
        return;
    }
    m_sessionAlive = false;
}

} // namespace egt::blebridge
