#pragma once

#include "tools/blebridge/application/BleBridgePorts.h"
#include "tools/blebridge/application/BleBridgeTypes.h"

namespace egt::blebridge {

/// Observer of the bridge session. Every callback runs on the bridge worker
/// thread: implementations must only enqueue and return; they must not touch
/// widgets or call back into the service.
class BleBridgeListener {
public:
    virtual ~BleBridgeListener() = default;

    virtual void onSnapshot(const BleBridgeSnapshotPtr &snapshot) = 0;
};

/// Use cases of the BLE-bridge context, as seen by the display.
///
/// Threading contract: one `blebridge-worker` thread owns the frame parser, the
/// pending-request map and the bridge state. Every command method validates its
/// arguments synchronously (returning false + a sentence) and sends the frame
/// asynchronously; the outcome arrives through the listener as a new snapshot.
/// `snapshot` is safe from any thread and keeps answering after shutdown.
class BleBridgeApi {
public:
    virtual ~BleBridgeApi() = default;

    // ---- serial session / transport -----------------------------------------
    virtual bool transportAvailable() const = 0;
    virtual QList<BridgeSession> sessions() const = 0;

    /// Listen to an already-open serial session (user action). The source is
    /// not opened here.
    virtual bool attachSession(const QString &sessionId, QString *error) = 0;
    /// Stop listening; the session itself stays open.
    virtual void detachSession() = 0;

    /// Open a new serial session at 921600 (flips DTR/RTS) and attach to it.
    /// Only ever called from an explicit user action. Returns the session id.
    virtual QString openSessionAtDefaultBaud(const QString &endpoint, QString *error) = 0;
    /// Close the session this tool opened, if any (never a foreign session).
    virtual void closeOwnedSession() = 0;
    virtual bool ownsSession() const = 0;
    virtual QString ownedSessionId() const = 0;

    // ---- bridge commands (asynchronous) -------------------------------------
    virtual bool ping(QString *error) = 0;
    virtual bool info(QString *error) = 0;
    virtual bool scanStart(quint16 durationMs, QString *error) = 0;
    virtual bool scanStop(QString *error) = 0;
    virtual bool connectAddress(const QString &address, bool random, QString *error) = 0;
    virtual bool connectName(const QString &name, QString *error) = 0;
    virtual bool disconnect(QString *error) = 0;
    virtual bool gattRead(quint16 uuid16, QString *error) = 0;
    virtual bool gattWrite(quint16 uuid16, const QByteArray &value, bool withResponse,
                           QString *error) = 0;
    virtual bool subscribe(quint16 uuid16, QString *error) = 0;
    virtual bool unsubscribe(quint16 uuid16, QString *error) = 0;
    /// `svcUuid16` 0 re-discovers the last successful service.
    virtual bool discoverServices(quint16 svcUuid16, QString *error) = 0;
    virtual bool reset(QString *error) = 0;

    virtual BleBridgeSnapshotPtr snapshot() const = 0;

    /// Register/unregister on the GUI thread. `removeListener` returns only
    /// after no callback is in flight for this listener.
    virtual void addListener(BleBridgeListener *listener) = 0;
    virtual void removeListener(BleBridgeListener *listener) = 0;

    /// Detach, stop the worker and close a session this tool opened. Idempotent.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::blebridge
