#pragma once

#include "tools/ppk2/application/dtos.h"
#include "tools/ppk2/application/facade.h"

#include <QObject>

#include <deque>
#include <mutex>
#include <variant>

class QTimer;

namespace egt::ppk2::presentation {

/// ProbeListener -> Qt signals, with a bounded queue in between.
///
/// Probe callbacks run on the worker thread; they only enqueue and return. A
/// 40 ms QTimer drains the queue on the GUI thread in order and emits the
/// signals. On overflow the oldest sample batch is sacrificed first - a dropped
/// snapshot would leave controls stale. The measurement and the on-disk capture
/// never pass through this queue: dropping costs pixels, never data.
class ProbeBridge : public QObject, public application::ProbeListener {
    Q_OBJECT
public:
    explicit ProbeBridge(int queueSize = 20000, int flushIntervalMs = 40,
                         QObject *parent = nullptr);
    ~ProbeBridge() override;

    // ProbeListener (called on the probe worker thread; enqueue only).
    void onSamples(const application::SampleBatch &batch) override;
    void onSnapshot(const application::ProbeSnapshot &snapshot) override;
    void onStats(const application::ProbeSnapshot &snapshot) override;

    int pending() const;
    int dropped() const;
    void start();
    void stop();
    /// Drain immediately (tests; the production path uses the 40 ms timer).
    void flushNow();

signals:
    void samplesReady(const egt::ppk2::application::SampleBatch &batch);
    void snapshotChanged(const egt::ppk2::application::ProbeSnapshot &snapshot);
    void statsUpdated(const egt::ppk2::application::ProbeSnapshot &snapshot);
    void overflowNotice(int dropped);

private:
    enum class Kind { Samples, Snapshot, Stats };
    using Event = std::variant<application::SampleBatch, application::ProbeSnapshot>;

    void enqueue(Kind kind, Event event);
    void evictOneLocked();
    void flush();

    mutable std::mutex m_mutex;
    std::deque<std::pair<Kind, Event>> m_events;
    int m_queueSize = 20000;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::ppk2::presentation
