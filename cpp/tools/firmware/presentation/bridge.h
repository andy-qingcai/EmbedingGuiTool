#pragma once

#include "tools/firmware/application/dtos.h"
#include "tools/firmware/application/facade.h"

#include <QMetaType>
#include <QMutex>
#include <QObject>
#include <QQueue>
#include <QTimer>

namespace egt::firmware {

/// Bounded queued bridge from the firmware worker thread to the GUI thread.
///
/// `onSnapshot` may run on the worker: it only enqueues the snapshot and
/// returns. A 40 ms timer on the GUI thread drains the queue and emits
/// `snapshotReady`, so the pane's slot runs on the GUI thread. When the queue
/// is full the oldest snapshot is dropped (it is superseded anyway) and the
/// count is reported through `snapshotsDropped`.
class FirmwareBridge final : public QObject, public IFirmwareListener {
    Q_OBJECT
public:
    explicit FirmwareBridge(QObject *parent = nullptr);
    ~FirmwareBridge() override;

    /// Called from the worker thread; thread-safe and non-blocking.
    void onSnapshot(const FirmwareSnapshot &snapshot) override;

    /// Stop delivering: stops the timer and drops what is queued. Idempotent.
    void stop();

    int droppedCount() const;

signals:
    void snapshotReady(const egt::firmware::FirmwareSnapshot &snapshot);
    void snapshotsDropped(int count);

private slots:
    void drain();

private:
    static constexpr int kQueueCapacity = 64;

    mutable QMutex m_mutex;
    QQueue<FirmwareSnapshot> m_pending;
    int m_dropped = 0;
    QTimer m_timer;
};

} // namespace egt::firmware
