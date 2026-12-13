#include "tools/imu/presentation/Bridge.h"

#include <QMutexLocker>
#include <QTimer>

#include <stdexcept>

namespace egt::imu::presentation {

ImuBridge::ImuBridge(int queueSize, int flushIntervalMs, QObject *parent)
    : QObject(parent), m_maxSize(queueSize)
{
    if (queueSize < 1) {
        throw std::invalid_argument("queueSize must be >= 1");
    }
    if (flushIntervalMs < 1) {
        throw std::invalid_argument("flushIntervalMs must be >= 1");
    }
    qRegisterMetaType<application::ImuSnapshot>("egt::imu::application::ImuSnapshot");
    qRegisterMetaType<application::CommandOutcome>("egt::imu::application::CommandOutcome");
    m_timer = new QTimer(this);
    m_timer->setInterval(flushIntervalMs);
    connect(m_timer, &QTimer::timeout, this, &ImuBridge::flush);
}

void ImuBridge::onSnapshot(const application::ImuSnapshot &snapshot)
{
    Event event;
    event.kind = Event::Kind::Snapshot;
    event.snapshot = snapshot;
    QMutexLocker locker(&m_mutex);
    if (!m_events.empty() && m_events.back().kind == Event::Kind::Snapshot) {
        m_events.back() = event; // coalesce: keep only the newest snapshot
        return;
    }
    if (static_cast<int>(m_events.size()) >= m_maxSize) {
        evictOne();
    }
    m_events.push_back(event);
}

void ImuBridge::onOutcome(const application::CommandOutcome &outcome)
{
    Event event;
    event.kind = Event::Kind::Outcome;
    event.outcome = outcome;
    QMutexLocker locker(&m_mutex);
    if (static_cast<int>(m_events.size()) >= m_maxSize) {
        evictOne();
    }
    m_events.push_back(event);
}

void ImuBridge::onLog(const QString &line)
{
    Event event;
    event.kind = Event::Kind::Log;
    event.line = line;
    QMutexLocker locker(&m_mutex);
    if (static_cast<int>(m_events.size()) >= m_maxSize) {
        evictOne();
    }
    m_events.push_back(event);
}

void ImuBridge::evictOne()
{
    for (auto it = m_events.begin(); it != m_events.end(); ++it) {
        if (it->kind != Event::Kind::Snapshot) {
            m_events.erase(it);
            ++m_dropped;
            return;
        }
    }
    m_events.pop_front();
    ++m_dropped;
}

void ImuBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void ImuBridge::stop()
{
    m_timer->stop();
}

int ImuBridge::pending() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<int>(m_events.size());
}

void ImuBridge::flush()
{
    std::deque<Event> events;
    int dropped = 0;
    {
        QMutexLocker locker(&m_mutex);
        events.swap(m_events);
        dropped = m_dropped;
        m_dropped = 0;
    }
    for (const Event &event : events) {
        switch (event.kind) {
        case Event::Kind::Snapshot:
            emit snapshotChanged(event.snapshot);
            break;
        case Event::Kind::Outcome:
            emit outcomeReady(event.outcome);
            break;
        case Event::Kind::Log:
            emit logLine(event.line);
            break;
        }
    }
    if (dropped > 0) {
        emit overflowNotice(dropped);
    }
}

} // namespace egt::imu::presentation
