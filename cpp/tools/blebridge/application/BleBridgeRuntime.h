#pragma once

#include "tools/blebridge/application/BleBridgeApi.h"
#include "tools/blebridge/application/BleBridgePorts.h"
#include "tools/blebridge/domain/RequestTracker.h"

#include <QVector>

#include <memory>
#include <thread>

namespace egt::blebridge {

struct BleBridgeRuntimeOptions {
    /// A response that does not arrive within this budget fails the request.
    qint64 requestTimeoutMs = 3000;
    /// How often the worker wakes to drain the transport and expire requests.
    int pollIntervalMs = 20;
    /// Minimum spacing of event-driven snapshots (request outcomes publish at
    /// once regardless).
    int publishIntervalMs = 20;
    int maxPendingRequests = proto::RequestTracker::kDefaultMaxPending;
    int maxScanDevices = kMaxScanDevices;
    int maxEventRows = kMaxEventRows;
    int maxNotificationRows = kMaxNotificationRows;
    int maxQueuedCommands = 64;
    int maxOutboundFrames = 64;
};

struct BleBridgeRuntimeState;

/// The bridge worker: one `blebridge-worker` thread that owns the frame parser,
/// the pending-request map and the bridge state.
///
/// A non-reentrant mutex guards the command queue, the outbound queue, the
/// published snapshot and the listener list; other threads take it only to post
/// a command, take outbound frames or read the snapshot. Listeners are never
/// called while it is held. The transport port is used from this thread only
/// (`drain`, `sessionAlive`), except `attach/detach/send` which the service
/// performs on the GUI thread as the source contract requires.
class BleBridgeRuntime {
public:
    explicit BleBridgeRuntime(std::shared_ptr<BleBridgeTransportPort> transport,
                              BleBridgeRuntimeOptions options = {});
    ~BleBridgeRuntime();

    BleBridgeRuntime(const BleBridgeRuntime &) = delete;
    BleBridgeRuntime &operator=(const BleBridgeRuntime &) = delete;

    void postAttach(const QString &sessionId, const QString &endpoint);
    void postDetach();
    void postRequest(quint8 cmd, const QByteArray &payload);
    void postTransportError(const QString &message);

    BleBridgeSnapshotPtr snapshot() const;
    /// Swap the frames the worker wants to send; the service writes them on the
    /// GUI thread.
    void takeOutbound(QVector<QByteArray> *frames);

    void addListener(BleBridgeListener *listener);
    /// Returns only after no callback is in flight for `listener`.
    void removeListener(BleBridgeListener *listener);

    /// Ask the worker to exit and wait up to `timeoutSeconds`; true when it
    /// ended in time. The runtime stays usable for snapshots either way.
    bool stop(double timeoutSeconds);

private:
    std::shared_ptr<BleBridgeRuntimeState> m_state;
    std::thread m_thread;
};

} // namespace egt::blebridge
