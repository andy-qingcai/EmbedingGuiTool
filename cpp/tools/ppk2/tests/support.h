#pragma once

#include "tools/ppk2/application/dtos.h"
#include "tools/ppk2/application/facade.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QList>
#include <QMutex>
#include <QThread>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace egt::ppk2::test {

inline const QString kTestPort = QStringLiteral("/dev/cu.fakeA");

inline bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QThread::msleep(2);
        QCoreApplication::processEvents();
    }
    return predicate();
}

inline application::SampleBatch makeBatch(qint64 startIndex, const QVector<float> &currents,
                                          const QByteArray &logic = {}, int missed = 0,
                                          qint64 timestampNs = 0)
{
    QByteArray bytes = logic;
    if (bytes.isEmpty()) {
        bytes = QByteArray(currents.size(), '\0');
    }
    return application::SampleBatch(startIndex, currents, bytes, missed, timestampNs);
}

/// Records every callback in arrival order, tagged with the delivering thread.
class RecordingProbeListener : public application::ProbeListener {
public:
    void onSamples(const application::SampleBatch &batch) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_batches.append(batch);
        m_sampleThreads.append(std::this_thread::get_id());
    }

    void onSnapshot(const application::ProbeSnapshot &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_states.append(snapshot.state);
        m_snapshots.append(snapshot);
    }

    void onStats(const application::ProbeSnapshot &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stats.append(snapshot);
    }

    QList<application::ProbeState> states() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_states;
    }

    QList<application::SampleBatch> batches() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_batches;
    }

    QList<application::ProbeSnapshot> stats() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_stats;
    }

    QList<application::ProbeSnapshot> snapshots() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshots;
    }

    QList<std::thread::id> sampleThreads() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_sampleThreads;
    }

    bool waitForState(application::ProbeState state, int timeoutMs = 2000) const
    {
        return waitUntil(
            [this, state] {
                std::lock_guard<std::mutex> lock(m_mutex);
                return !m_states.isEmpty() && m_states.last() == state;
            },
            timeoutMs);
    }

    std::optional<application::ProbeSnapshot> latestSnapshot() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshots.isEmpty()) {
            return std::nullopt;
        }
        return m_snapshots.last();
    }

private:
    mutable std::mutex m_mutex;
    QList<application::ProbeState> m_states;
    QList<application::ProbeSnapshot> m_snapshots;
    QList<application::SampleBatch> m_batches;
    QList<std::thread::id> m_sampleThreads;
    QList<application::ProbeSnapshot> m_stats;
};

/// A listener whose every callback throws: the service must isolate it.
class FailingProbeListener : public application::ProbeListener {
public:
    void onSamples(const application::SampleBatch &) override
    {
        ++calls;
        throw std::runtime_error("failing listener");
    }
    void onSnapshot(const application::ProbeSnapshot &) override
    {
        ++calls;
        throw std::runtime_error("failing listener");
    }
    void onStats(const application::ProbeSnapshot &) override
    {
        ++calls;
        throw std::runtime_error("failing listener");
    }
    std::atomic<int> calls{0};
};

} // namespace egt::ppk2::test
