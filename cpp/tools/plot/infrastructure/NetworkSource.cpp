#include "tools/plot/infrastructure/NetworkSource.h"

#include "tools/plot/infrastructure/NetworkWorker.h"

#include <QMetaObject>
#include <QMutexLocker>
#include <QThread>
#include <QUrl>

namespace egt::plot {

struct NetworkSource::Entry {
    QString id;
    QString endpoint;
    egt::SourceState state = egt::SourceState::Opening;
    QString error;
    QThread *thread = nullptr;
    NetworkWorker *worker = nullptr;
};

NetworkSource::NetworkSource(QObject *parent) : QObject(parent) {}

NetworkSource::~NetworkSource()
{
    shutdown();
}

QList<egt::SourceSessionInfo> NetworkSource::sourceSessions() const
{
    QList<egt::SourceSessionInfo> result;
    for (const QString &id : m_order) {
        const auto entry = m_sessions.value(id);
        if (!entry || entry->state == egt::SourceState::Closed) {
            continue;
        }
        egt::SourceSessionInfo info;
        info.id = entry->id;
        info.endpoint = entry->endpoint;
        info.state = entry->state;
        info.error = entry->error;
        result.append(info);
    }
    return result;
}

QString NetworkSource::openSession(const egt::SourceOpenRequest &request, QString *error)
{
    const QString endpoint = request.endpoint.trimmed();
    const QUrl url(endpoint);
    const QString scheme = url.scheme().toLower();
    if (!(scheme == QStringLiteral("tcp") || scheme == QStringLiteral("telnet")
          || scheme == QStringLiteral("udp"))) {
        if (error != nullptr) {
            *error = QStringLiteral("网络端点只支持 tcp:// / telnet:// / udp://");
        }
        return {};
    }
    if (url.host().isEmpty() || url.port() <= 0) {
        if (error != nullptr) {
            *error = QStringLiteral("网络端点需要 host:port：%1").arg(endpoint);
        }
        return {};
    }
    if (isEndpointBusy(endpoint)) {
        if (error != nullptr) {
            *error = QStringLiteral("网络端点已连接：%1").arg(endpoint);
        }
        return {};
    }
    auto entry = std::make_shared<Entry>();
    entry->id = QStringLiteral("net-%1").arg(m_nextId++);
    entry->endpoint = endpoint;
    entry->thread = new QThread(this);
    entry->thread->setObjectName(QStringLiteral("plot-net"));
    entry->worker = new NetworkWorker(entry->id, url);
    entry->worker->moveToThread(entry->thread);
    connect(entry->thread, &QThread::finished, entry->worker, &QObject::deleteLater);
    const QString id = entry->id;
    connect(entry->worker, &NetworkWorker::opened, this,
            [this, id](bool ok, const QString &message) {
                const auto found = m_sessions.value(id);
                if (!found) {
                    return;
                }
                found->state = ok ? egt::SourceState::Open : egt::SourceState::Error;
                found->error = ok ? QString() : message;
                publishSessions();
            });
    connect(entry->worker, &NetworkWorker::failure, this,
            [this, id](const QString &message) {
                const auto found = m_sessions.value(id);
                if (!found) {
                    return;
                }
                found->state = egt::SourceState::Error;
                found->error = message;
                publishSessions();
            });
    connect(entry->worker, &NetworkWorker::closed, this,
            [this, id]() {
                const auto found = m_sessions.value(id);
                if (!found) {
                    return;
                }
                found->state = egt::SourceState::Closed;
                publishSessions();
            });
    connect(entry->worker, &NetworkWorker::rawChunk, this,
            [this](const egt::RawChunk &chunk) { dispatchRaw(chunk); }, Qt::DirectConnection);
    m_sessions.insert(id, entry);
    m_order.append(id);
    entry->thread->start();
    QMetaObject::invokeMethod(entry->worker, "start", Qt::QueuedConnection);
    publishSessions();
    return id;
}

void NetworkSource::closeSession(const QString &sessionId)
{
    const auto entry = m_sessions.value(sessionId);
    if (!entry) {
        return;
    }
    entry->state = egt::SourceState::Closing;
    publishSessions();
    if (entry->worker != nullptr && entry->thread != nullptr && entry->thread->isRunning()) {
        QMetaObject::invokeMethod(entry->worker, "stop", Qt::QueuedConnection);
    }
}

qint64 NetworkSource::send(const QString &sessionId, const QByteArray &bytes, QString *error)
{
    const auto entry = m_sessions.value(sessionId);
    if (!entry || entry->state != egt::SourceState::Open) {
        if (error != nullptr) {
            *error = QStringLiteral("网络会话未连接");
        }
        return -1;
    }
    if (entry->worker != nullptr) {
        QMetaObject::invokeMethod(
            entry->worker, [worker = entry->worker, bytes]() { worker->write(bytes); },
            Qt::QueuedConnection);
    }
    return bytes.size();
}

bool NetworkSource::isEndpointBusy(const QString &endpoint) const
{
    for (const auto &entry : m_sessions) {
        if (entry->state != egt::SourceState::Closed
            && entry->state != egt::SourceState::Error
            && entry->endpoint == endpoint) {
            return true;
        }
    }
    return false;
}

void NetworkSource::dispatchRaw(const egt::RawChunk &chunk)
{
    QMutexLocker locker(&m_listenerMutex);
    for (egt::IRawSourceListener *listener : m_listeners) {
        listener->onRawChunk(chunk);
    }
}

void NetworkSource::publishSessions()
{
    QMutexLocker locker(&m_listenerMutex);
    const QList<egt::SourceSessionInfo> sessions = sourceSessions();
    for (egt::IRawSourceListener *listener : m_listeners) {
        listener->onSourceSessions(sessions);
    }
}

void NetworkSource::subscribe(egt::IRawSourceListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    QMutexLocker locker(&m_listenerMutex);
    if (!m_listeners.contains(listener)) {
        m_listeners.append(listener);
    }
}

void NetworkSource::unsubscribe(egt::IRawSourceListener *listener)
{
    QMutexLocker locker(&m_listenerMutex);
    m_listeners.removeAll(listener);
}

void NetworkSource::shutdown()
{
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;
    for (const QString &id : m_order) {
        const auto entry = m_sessions.value(id);
        if (!entry) {
            continue;
        }
        if (entry->worker != nullptr && entry->thread != nullptr && entry->thread->isRunning()) {
            QMetaObject::invokeMethod(entry->worker, "stop", Qt::BlockingQueuedConnection);
            entry->thread->quit();
            entry->thread->wait(3000);
        }
        entry->state = egt::SourceState::Closed;
        entry->worker = nullptr; // deleted by finished->deleteLater
        if (entry->thread != nullptr) {
            delete entry->thread;
            entry->thread = nullptr;
        }
    }
    m_sessions.clear();
    m_order.clear();
    QMutexLocker locker(&m_listenerMutex);
    m_listeners.clear();
}

} // namespace egt::plot
