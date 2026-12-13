#pragma once

#include "tools/tsprof/application/dtos.h"
#include "tools/tsprof/application/facade.h"

#include <QMetaType>
#include <QMutex>
#include <QObject>
#include <QQueue>
#include <QTimer>

namespace egt::tsprof {

/// Bounded queued bridge from the tsprof worker thread to the GUI thread.
///
/// `onSnapshot` may run on the worker: it only enqueues the snapshot and
/// returns. A 40 ms timer on the GUI thread drains the queue and emits
/// `snapshotReady`, so the pane's slot runs on the GUI thread. Snapshots are
/// state, so when the queue is full the oldest one is dropped (it is superseded
/// anyway) and the count is reported through `snapshotsDropped`.
class TsprofBridge final : public QObject, public ITsprofListener {
    Q_OBJECT
public:
    explicit TsprofBridge(QObject *parent = nullptr, int queueCapacity = 64,
                          int flushIntervalMs = 40);
    ~TsprofBridge() override;

    /// Called from the worker thread; thread-safe and non-blocking.
    void onSnapshot(const TsprofSnapshot &snapshot) override;

    /// Stop delivering: stops the timer and drops what is queued. Idempotent.
    void stop();

    int pending() const;
    int droppedCount() const;

signals:
    void snapshotReady(const egt::tsprof::TsprofSnapshot &snapshot);
    void snapshotsDropped(int count);

public slots:
    void drain();

private:
    mutable QMutex m_mutex;
    QQueue<TsprofSnapshot> m_pending;
    int m_capacity = 64;
    int m_dropped = 0;
    QTimer m_timer;
};

} // namespace egt::tsprof
