#include "tools/autotest/presentation/Bridge.h"

#include <QMutexLocker>
#include <QTimer>

#include <stdexcept>

namespace egt::autotest {

AutotestBridge::AutotestBridge(int queueSize, int flushIntervalMs, QObject *parent)
    : QObject(parent), m_maxSize(queueSize)
{
    if (queueSize < 1) {
        throw std::invalid_argument("queueSize must be >= 1");
    }
    if (flushIntervalMs < 1) {
        throw std::invalid_argument("flushIntervalMs must be >= 1");
    }
    qRegisterMetaType<egt::autotest::RunSnapshot>("egt::autotest::RunSnapshot");
    qRegisterMetaType<egt::autotest::StepResult>("egt::autotest::StepResult");
    qRegisterMetaType<egt::autotest::TranscriptEntry>("egt::autotest::TranscriptEntry");
    m_timer = new QTimer(this);
    m_timer->setInterval(flushIntervalMs);
    connect(m_timer, &QTimer::timeout, this, &AutotestBridge::flush);
}

void AutotestBridge::onSnapshot(const RunSnapshot &snapshot)
{
    Event event;
    event.kind = Event::Kind::Snapshot;
    event.snapshot = snapshot;
    enqueue(event);
}

void AutotestBridge::onResult(const StepResult &result)
{
    Event event;
    event.kind = Event::Kind::Result;
    event.result = result;
    enqueue(event);
}

void AutotestBridge::onTranscript(const TranscriptEntry &entry)
{
    Event event;
    event.kind = Event::Kind::Transcript;
    event.entry = entry;
    enqueue(event);
}

void AutotestBridge::enqueue(const Event &event)
{
    QMutexLocker locker(&m_mutex);
    if (static_cast<int>(m_events.size()) >= m_maxSize) {
        evictOne();
    }
    m_events.push_back(event);
}

void AutotestBridge::evictOne()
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

void AutotestBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void AutotestBridge::stop()
{
    m_timer->stop();
}

int AutotestBridge::pending() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<int>(m_events.size());
}

void AutotestBridge::flush()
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
        case Event::Kind::Result:
            emit resultReady(event.result);
            break;
        case Event::Kind::Transcript:
            emit transcriptReady(event.entry);
            break;
        }
    }
    if (dropped > 0) {
        emit overflowNotice(dropped);
    }
}

} // namespace egt::autotest
