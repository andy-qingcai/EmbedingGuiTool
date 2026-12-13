#pragma once

#include "tools/imu/application/Dtos.h"
#include "tools/imu/application/Facade.h"

#include <QMutex>
#include <QObject>

#include <deque>

class QTimer;

namespace egt::imu::presentation {

/// Bounded worker -> GUI hand-off.
///
/// The worker calls listener methods on its own thread. The bridge only enqueues
/// under a mutex and a QTimer drains it on the GUI thread. Snapshots coalesce
/// (a newer snapshot replaces an undrained one), so a slow GUI cannot build a
/// backlog; on overflow the oldest non-snapshot event is dropped first and the
/// loss is reported.
class ImuBridge final : public QObject, public application::ImuListener {
    Q_OBJECT
public:
    explicit ImuBridge(int queueSize = 256, int flushIntervalMs = 33,
                       QObject *parent = nullptr);

    void onSnapshot(const application::ImuSnapshot &snapshot) override;
    void onOutcome(const application::CommandOutcome &outcome) override;
    void onLog(const QString &line) override;

    void start();
    void stop();
    int pending() const;

signals:
    void snapshotChanged(const egt::imu::application::ImuSnapshot &snapshot);
    void outcomeReady(const egt::imu::application::CommandOutcome &outcome);
    void logLine(const QString &line);
    void overflowNotice(int dropped);

private slots:
    void flush();

private:
    struct Event {
        enum class Kind { Snapshot, Outcome, Log };
        Kind kind = Kind::Snapshot;
        application::ImuSnapshot snapshot;
        application::CommandOutcome outcome;
        QString line;
    };

    void enqueue(const Event &event);
    void evictOne();

    mutable QMutex m_mutex;
    std::deque<Event> m_events;
    int m_maxSize = 256;
    int m_dropped = 0;
    QTimer *m_timer = nullptr;
};

} // namespace egt::imu::presentation
