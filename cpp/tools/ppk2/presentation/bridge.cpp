#include "tools/ppk2/presentation/bridge.h"

#include <QTimer>

#include <algorithm>

namespace egt::ppk2::presentation {

ProbeBridge::ProbeBridge(int queueSize, int flushIntervalMs, QObject *parent)
    : QObject(parent)
    , m_queueSize(std::max(1, queueSize))
{
    qRegisterMetaType<application::SampleBatch>("egt::ppk2::application::SampleBatch");
    qRegisterMetaType<application::ProbeSnapshot>("egt::ppk2::application::ProbeSnapshot");
    m_timer = new QTimer(this);
    m_timer->setInterval(std::max(1, flushIntervalMs));
    connect(m_timer, &QTimer::timeout, this, &ProbeBridge::flush);
}

ProbeBridge::~ProbeBridge() = default;

void ProbeBridge::onSamples(const application::SampleBatch &batch)
{
    enqueue(Kind::Samples, batch);
}

void ProbeBridge::onSnapshot(const application::ProbeSnapshot &snapshot)
{
    enqueue(Kind::Snapshot, snapshot);
}

void ProbeBridge::onStats(const application::ProbeSnapshot &snapshot)
{
    enqueue(Kind::Stats, snapshot);
}

void ProbeBridge::enqueue(Kind kind, Event event)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_events.size()) >= m_queueSize) {
        evictOneLocked();
    }
    m_events.emplace_back(kind, std::move(event));
}

void ProbeBridge::evictOneLocked()
{
    for (auto it = m_events.begin(); it != m_events.end(); ++it) {
        if (it->first == Kind::Samples) {
            m_events.erase(it);
            ++m_dropped;
            return;
        }
    }
    m_events.pop_front(); // nothing but state/stats queued: oldest goes
    ++m_dropped;
}

int ProbeBridge::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_events.size());
}

int ProbeBridge::dropped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dropped;
}

void ProbeBridge::start()
{
    if (!m_timer->isActive()) {
        m_timer->start();
    }
}

void ProbeBridge::stop()
{
    m_timer->stop();
}

void ProbeBridge::flushNow()
{
    flush();
}

void ProbeBridge::flush()
{
    std::deque<std::pair<Kind, Event>> events;
    int dropped = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        events.swap(m_events);
        dropped = m_dropped;
        m_dropped = 0;
    }
    if (events.empty() && dropped == 0) {
        return;
    }
    for (auto &[kind, event] : events) {
        if (kind == Kind::Samples) {
            emit samplesReady(std::get<application::SampleBatch>(event));
        } else if (kind == Kind::Snapshot) {
            emit snapshotChanged(std::get<application::ProbeSnapshot>(event));
        } else {
            emit statsUpdated(std::get<application::ProbeSnapshot>(event));
        }
    }
    if (dropped > 0) {
        emit overflowNotice(dropped);
    }
}

} // namespace egt::ppk2::presentation
