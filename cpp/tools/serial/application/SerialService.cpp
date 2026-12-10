#include "tools/serial/application/SerialService.h"

#include "tools/serial/infrastructure/SerialWorker.h"

#include <QMetaObject>
#include <QMutexLocker>
#include <QSerialPortInfo>
#include <QThread>

namespace egt::serial {

struct SerialSessionEntry {
    QString id;
    SerialConfig config;
    SessionSnapshot snapshot;
    QThread *thread = nullptr;
    SerialWorker *worker = nullptr;
};

SerialService::SerialService(const QString &workspace, QObject *parent)
    : QObject(parent), m_workspace(workspace)
{
    qRegisterMetaType<QList<egt::serial::StreamRecord>>("QList<egt::serial::StreamRecord>");
    qRegisterMetaType<egt::serial::SessionSnapshot>("egt::serial::SessionSnapshot");
    qRegisterMetaType<egt::RawChunk>("egt::RawChunk");
}

SerialService::~SerialService()
{
    shutdown();
}

SerialSessionEntry *SerialService::findEntry(const QString &sessionId) const
{
    const auto it = m_sessions.find(sessionId);
    return it == m_sessions.end() ? nullptr : it.value().get();
}

QString SerialService::nextSessionId()
{
    return QStringLiteral("serial-%1").arg(m_nextId++);
}

QList<PortInfo> SerialService::listPorts(QString *error)
{
    Q_UNUSED(error);
    QList<PortInfo> ports;
    const auto infos = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &info : infos) {
        ports.append({info.portName(),
                      info.description().isEmpty() ? info.portName() : info.description(),
                      info.serialNumber(), false});
    }
    const QList<QPair<QString, QString>> virtualPorts = {
        {QStringLiteral("sim://perf"), QStringLiteral("模拟性能源（约 6.5 MB/s）")},
        {QStringLiteral("sim://echo"), QStringLiteral("模拟回显设备")},
        {QStringLiteral("sim://sensor"), QStringLiteral("模拟温湿度传感器")},
        {QStringLiteral("sim://binary"), QStringLiteral("模拟二进制定长帧")},
        {QStringLiteral("sim://matrix"), QStringLiteral("模拟 24×32 热图矩阵")},
    };
    for (const auto &[endpoint, description] : virtualPorts) {
        ports.append({endpoint, description, QString(), true});
    }
    return ports;
}

QString SerialService::openSession(const SerialConfig &config, bool capture, QString *error)
{
    QString message;
    if (!validateSerialConfig(config, &message)) {
        if (error != nullptr) {
            *error = message;
        }
        return QString();
    }
    if (isEndpointBusy(config.endpoint)) {
        if (error != nullptr) {
            *error = QStringLiteral("端口已被占用：%1").arg(config.endpoint);
        }
        return QString();
    }

    auto entry = std::make_shared<SerialSessionEntry>();
    entry->id = nextSessionId();
    entry->config = config;
    entry->snapshot.id = entry->id;
    entry->snapshot.config = config;
    entry->snapshot.state = SessionState::Opening;
    entry->snapshot.capturing = capture;

    entry->thread = new QThread(this);
    entry->thread->setObjectName(QStringLiteral("serial-worker"));
    entry->worker = new SerialWorker(entry->id);
    entry->worker->moveToThread(entry->thread);
    connect(entry->thread, &QThread::finished, entry->worker, &QObject::deleteLater);

    const QString sessionId = entry->id;
    connect(entry->worker, &SerialWorker::opened, this,
            [this, sessionId](bool ok, const QString &text) { onOpened(sessionId, ok, text); });
    connect(entry->worker, &SerialWorker::closed, this,
            [this, sessionId]() { onClosed(sessionId); });
    connect(entry->worker, &SerialWorker::failure, this,
            [this, sessionId](const QString &text) { onFailure(sessionId, text); });
    connect(entry->worker, &SerialWorker::recordsReady, this,
            [this, sessionId](const QList<StreamRecord> &records) { onRecords(sessionId, records); });
    connect(entry->worker, &SerialWorker::stats, this,
            [this, sessionId](quint64 rx, quint64 tx, quint64 dropped, int rate) {
                onStats(sessionId, rx, tx, dropped, rate);
            });
    connect(entry->worker, &SerialWorker::capturePathChanged, this,
            [this, sessionId](const QString &path) {
                if (SerialSessionEntry *found = findEntry(sessionId)) {
                    found->snapshot.capturePath = path;
                    publish(sessionId);
                }
            });
    // Raw chunks must reach consumers on the producer's thread: the consumer
    // adapter only enqueues, so this is a short, non-blocking direct hop.
    connect(entry->worker, &SerialWorker::rawChunk, this,
            [this](const egt::RawChunk &chunk) { dispatchRaw(chunk); }, Qt::DirectConnection);

    m_sessions.insert(entry->id, entry);
    m_order.append(entry->id);
    entry->thread->start();
    QMetaObject::invokeMethod(
        entry->worker,
        [worker = entry->worker, config, capture, workspace = m_workspace]() {
            worker->start(config, capture, workspace);
        },
        Qt::QueuedConnection);
    publish(entry->id);
    return sessionId;
}

QString SerialService::openSession(const egt::SourceOpenRequest &request, QString *error)
{
    SerialConfig config;
    config.endpoint = request.endpoint;
    config.baudRate = request.baudRate;
    return openSession(config, request.capture, error);
}

void SerialService::onOpened(const QString &sessionId, bool ok, const QString &message)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    entry->snapshot.state = ok ? SessionState::Open : SessionState::Error;
    entry->snapshot.error = ok ? QString() : message;
    if (!ok) {
        entry->snapshot.capturing = false;
        emit sessionFailed(sessionId, message);
    }
    publish(sessionId);
}

void SerialService::onClosed(const QString &sessionId)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    entry->snapshot.state = SessionState::Closed;
    publish(sessionId);
    const auto it = m_sessions.find(sessionId);
    if (it == m_sessions.end()) {
        return;
    }
    std::shared_ptr<SerialSessionEntry> owned = it.value();
    m_sessions.erase(it);
    m_order.removeAll(sessionId);
    QThread *thread = owned->thread;
    SerialWorker *worker = owned->worker;
    if (thread != nullptr) {
        thread->quit();
        thread->wait(3000);
    }
    // QThread processes deferred-delete events after `finished`, so the
    // worker deletes itself through the finished->deleteLater connection.
    Q_UNUSED(worker);
    owned->worker = nullptr;
    if (thread != nullptr) {
        delete thread;
    }
    owned->thread = nullptr;
    notifyRawSessions();
}

void SerialService::onFailure(const QString &sessionId, const QString &message)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    entry->snapshot.state = SessionState::Error;
    entry->snapshot.error = message;
    entry->snapshot.capturing = false;
    publish(sessionId);
    emit sessionFailed(sessionId, message);
}

void SerialService::onRecords(const QString &sessionId, const QList<StreamRecord> &records)
{
    if (records.isEmpty() || findEntry(sessionId) == nullptr) {
        return;
    }
    QList<SerialListener *> listeners;
    {
        QMutexLocker locker(&m_listenerMutex);
        listeners = m_serialListeners;
    }
    for (SerialListener *listener : listeners) {
        listener->onRecords(sessionId, records);
    }
    emit recordsReady(sessionId, records);
}

void SerialService::onStats(const QString &sessionId, quint64 rx, quint64 tx, quint64 dropped, int rate)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    entry->snapshot.rxBytes = rx;
    entry->snapshot.txBytes = tx;
    entry->snapshot.droppedRecords = dropped;
    entry->snapshot.rateBytesPerSec = rate;
    publish(sessionId);
}

void SerialService::publish(const QString &sessionId)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    const SessionSnapshot snapshot = entry->snapshot;
    QList<SerialListener *> listeners;
    {
        QMutexLocker locker(&m_listenerMutex);
        listeners = m_serialListeners;
    }
    for (SerialListener *listener : listeners) {
        listener->onSessionChanged(snapshot);
    }
    emit sessionChanged(snapshot);
    notifyRawSessions();
}

void SerialService::notifyRawSessions()
{
    QMutexLocker locker(&m_listenerMutex);
    if (m_rawListeners.isEmpty()) {
        return;
    }
    const QList<egt::SourceSessionInfo> sessions = sourceSessions();
    for (egt::IRawSourceListener *listener : m_rawListeners) {
        listener->onSourceSessions(sessions);
    }
}

void SerialService::dispatchRaw(const egt::RawChunk &chunk)
{
    // Hold the listener mutex while dispatching: unsubscribe() then has a
    // hard guarantee that no callback is in flight when it returns. Listener
    // callbacks must only enqueue/copy and never call back into the service.
    QMutexLocker locker(&m_listenerMutex);
    for (egt::IRawSourceListener *listener : m_rawListeners) {
        listener->onRawChunk(chunk);
    }
}

void SerialService::closeSession(const QString &sessionId)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    entry->snapshot.state = SessionState::Closing;
    publish(sessionId);
    if (entry->worker != nullptr && entry->thread != nullptr && entry->thread->isRunning()) {
        QMetaObject::invokeMethod(entry->worker, "stop", Qt::QueuedConnection);
    }
}

void SerialService::closeAll()
{
    const QList<QString> ids = m_order;
    for (const QString &id : ids) {
        closeSession(id);
    }
}

qint64 SerialService::send(const QString &sessionId, const QByteArray &payload, QString *error)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("会话不存在：%1").arg(sessionId);
        }
        return -1;
    }
    if (entry->snapshot.state != SessionState::Open) {
        if (error != nullptr) {
            *error = QStringLiteral("会话未打开");
        }
        return -1;
    }
    if (payload.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("发送内容为空");
        }
        return 0;
    }
    if (entry->worker != nullptr) {
        QMetaObject::invokeMethod(
            entry->worker, [worker = entry->worker, payload]() { worker->write(payload); },
            Qt::QueuedConnection);
    }
    return payload.size();
}

bool SerialService::isEndpointBusy(const QString &endpoint) const
{
    const SerialConfig probe{endpoint};
    const QString key = probe.endpointKey();
    for (const auto &entry : m_sessions) {
        if (entry->snapshot.state == SessionState::Closed) {
            continue;
        }
        if (entry->config.endpointKey() == key) {
            return true;
        }
    }
    return false;
}

QList<SessionSnapshot> SerialService::sessions() const
{
    QList<SessionSnapshot> result;
    for (const QString &id : m_order) {
        const SerialSessionEntry *entry = findEntry(id);
        if (entry != nullptr && entry->snapshot.state != SessionState::Closed) {
            result.append(entry->snapshot);
        }
    }
    return result;
}

std::optional<SessionSnapshot> SerialService::session(const QString &sessionId) const
{
    const SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return std::nullopt;
    }
    return entry->snapshot;
}

void SerialService::setCapture(const QString &sessionId, bool enabled)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    entry->snapshot.capturing = enabled;
    if (entry->worker != nullptr) {
        QMetaObject::invokeMethod(
            entry->worker, [worker = entry->worker, enabled]() { worker->setCapture(enabled); },
            Qt::QueuedConnection);
    }
    publish(sessionId);
}

void SerialService::setFraming(const QString &sessionId, FramingMode mode)
{
    SerialSessionEntry *entry = findEntry(sessionId);
    if (entry == nullptr) {
        return;
    }
    entry->snapshot.framing = mode;
    if (entry->worker != nullptr) {
        QMetaObject::invokeMethod(
            entry->worker, [worker = entry->worker, mode]() { worker->setFraming(mode); },
            Qt::QueuedConnection);
    }
    publish(sessionId);
}

void SerialService::subscribe(SerialListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    QMutexLocker locker(&m_listenerMutex);
    if (!m_serialListeners.contains(listener)) {
        m_serialListeners.append(listener);
    }
}

void SerialService::unsubscribe(SerialListener *listener)
{
    QMutexLocker locker(&m_listenerMutex);
    m_serialListeners.removeAll(listener);
}

void SerialService::subscribe(egt::IRawSourceListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    QMutexLocker locker(&m_listenerMutex);
    if (!m_rawListeners.contains(listener)) {
        m_rawListeners.append(listener);
    }
}

void SerialService::unsubscribe(egt::IRawSourceListener *listener)
{
    QMutexLocker locker(&m_listenerMutex);
    m_rawListeners.removeAll(listener);
}

QList<egt::SourceSessionInfo> SerialService::sourceSessions() const
{
    QList<egt::SourceSessionInfo> result;
    for (const QString &id : m_order) {
        const SerialSessionEntry *entry = findEntry(id);
        if (entry == nullptr || entry->snapshot.state == SessionState::Closed) {
            continue;
        }
        egt::SourceSessionInfo info;
        info.id = entry->id;
        info.endpoint = entry->config.endpoint;
        info.baudRate = entry->config.baudRate;
        switch (entry->snapshot.state) {
        case SessionState::Opening:
            info.state = egt::SourceState::Opening;
            break;
        case SessionState::Open:
            info.state = egt::SourceState::Open;
            break;
        case SessionState::Closing:
            info.state = egt::SourceState::Closing;
            break;
        case SessionState::Error:
            info.state = egt::SourceState::Error;
            break;
        case SessionState::Closed:
            info.state = egt::SourceState::Closed;
            break;
        }
        info.capturing = entry->snapshot.capturing;
        info.capturePath = entry->snapshot.capturePath;
        info.error = entry->snapshot.error;
        info.rxBytes = entry->snapshot.rxBytes;
        info.txBytes = entry->snapshot.txBytes;
        result.append(info);
    }
    return result;
}

void SerialService::stopEntry(SerialSessionEntry *entry, bool waitForWorker)
{
    if (entry == nullptr) {
        return;
    }
    if (entry->worker != nullptr && entry->thread != nullptr && entry->thread->isRunning()) {
        QMetaObject::invokeMethod(entry->worker, "stop",
                                  waitForWorker ? Qt::BlockingQueuedConnection
                                                : Qt::QueuedConnection);
    }
}

void SerialService::shutdown()
{
    if (m_shutdownDone) {
        return;
    }
    m_shutdownDone = true;
    const QList<QString> ids = m_order;
    for (const QString &id : ids) {
        SerialSessionEntry *entry = findEntry(id);
        if (entry == nullptr) {
            continue;
        }
        stopEntry(entry, true);
        if (entry->thread != nullptr) {
            entry->thread->quit();
            entry->thread->wait(3000);
        }
        // The worker is deleted by its thread's finished->deleteLater hook.
        entry->worker = nullptr;
        if (entry->thread != nullptr) {
            delete entry->thread;
            entry->thread = nullptr;
        }
        entry->snapshot.state = SessionState::Closed;
    }
    m_sessions.clear();
    m_order.clear();
    {
        QMutexLocker locker(&m_listenerMutex);
        m_serialListeners.clear();
        m_rawListeners.clear();
    }
}

} // namespace egt::serial
