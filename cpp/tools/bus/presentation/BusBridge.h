#pragma once

#include "tools/bus/application/Api.h"

#include <QMetaType>
#include <QMutex>
#include <QObject>
#include <QQueue>
#include <QTimer>

namespace egt::bus {

/// Bounded queued bridge from the bus worker thread to the GUI thread.
///
/// `onSnapshot` may run on the worker: it only enqueues the immutable snapshot
/// and returns. A 40 ms timer on the GUI thread drains the queue and emits
/// `snapshotReady`. Snapshots are state, so on overflow the oldest queued one
/// is dropped (it is superseded anyway) and the count is reported through
/// `snapshotsDropped`.
class BusBridge final : public QObject, public IBusListener {
    Q_OBJECT
public:
    explicit BusBridge(QObject *parent = nullptr, int queueCapacity = 64,
                       int flushIntervalMs = 40);
    ~BusBridge() override;

    void onSnapshot(const BusSnapshotPtr &snapshot) override;

    void start();
    /// Stop delivering: stops the timer; queued snapshots stay queued.
    void stop();

    int pending() const;
    int droppedCount() const;

signals:
    void snapshotReady(const egt::bus::BusSnapshotPtr &snapshot);
    void snapshotsDropped(int count);

public slots:
    void drain();

private:
    mutable QMutex m_mutex;
    QQueue<BusSnapshotPtr> m_pending;
    int m_capacity = 64;
    int m_dropped = 0;
    QTimer m_timer;
};

} // namespace egt::bus
