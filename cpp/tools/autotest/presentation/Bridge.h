#pragma once

#include "tools/autotest/application/Dtos.h"
#include "tools/autotest/application/Ports.h"

#include <QMutex>
#include <QObject>

#include <deque>

class QTimer;

namespace egt::autotest {

/// Display-stage bridge: the runtime calls listeners on its own thread; the
/// bridge only enqueues into a bounded, locked queue and a QTimer drains it in
/// order on the GUI thread. Snapshots are the last thing sacrificed on
/// overflow; the loss is counted and reported.
class AutotestBridge final : public QObject, public AutotestListener {
    Q_OBJECT
public:
    explicit AutotestBridge(int queueSize = 512, int flushIntervalMs = 40,
                            QObject *parent = nullptr);

    // AutotestListener (worker thread; enqueue only).
    void onSnapshot(const RunSnapshot &snapshot) override;
    void onResult(const StepResult &result) override;
    void onTranscript(const TranscriptEntry &entry) override;

    void start();
    void stop();
    int pending() const;

signals:
    void snapshotChanged(const egt::autotest::RunSnapshot &snapshot);
    void resultReady(const egt::autotest::StepResult &result);
    void transcriptReady(const egt::autotest::TranscriptEntry &entry);
    void overflowNotice(int dropped);

private slots:
    void flush();

private:
    struct Event {
        enum class Kind { Snapshot, Result, Transcript };
        Kind kind = Kind::Snapshot;
        RunSnapshot snapshot;
        StepResult result;
        TranscriptEntry entry;
    };

    void enqueue(const Event &event);
    void evictOne();

    mutable QMutex m_mutex;
    std::deque<Event> m_events;
    int m_maxSize = 512;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::autotest
