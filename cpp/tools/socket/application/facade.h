#pragma once

#include "tools/socket/application/dtos.h"

#include <QByteArray>
#include <QString>

#include <functional>

namespace egt::socket {

using Unsubscribe = std::function<void()>;

/// Observer of one socket session. All methods are called on the worker thread.
class NetListener {
public:
    virtual ~NetListener() = default;

    /// One RX, TX or SYS line, in stream order.
    virtual void onMessage(const NetMessage &message) = 0;

    /// State, endpoint, counters or the last error changed.
    virtual void onSnapshot(const NetSnapshot &snapshot) = 0;
};

/// Use cases of the socket context, as seen by the display.
///
/// Threading contract: one worker thread owns the socket, its state machine and
/// the counters. The GUI only posts commands through a bounded queue. Every
/// listener callback runs on the worker thread and must return quickly; the
/// display bridges them with a queued Qt timer.
///
/// Nothing here opens a socket on its own: every open is the direct result of
/// one of these use cases, called from a user action.
class NetApi {
public:
    virtual ~NetApi() = default;

    /// Dial `endpoint` with TCP. Throws for a bad endpoint or when one is active.
    /// A refusal or timeout arrives asynchronously through `snapshot().error`.
    virtual void connect(const Endpoint &endpoint) = 0;

    /// Listen for TCP clients on `endpoint`; loopback hosts only.
    virtual void listen(const Endpoint &endpoint) = 0;

    /// Bind a UDP endpoint; replies go to the peer that last sent a datagram.
    /// Loopback hosts only.
    virtual void bind(const Endpoint &endpoint) = 0;

    /// Close the socket and return to Idle. Idempotent.
    virtual void disconnect() = 0;

    /// Queue `data` for the socket. Throws when nothing is connected or the
    /// payload is empty; an actual send failure arrives through the listener.
    virtual void send(const QByteArray &data) = 0;

    virtual NetSnapshot snapshot() const = 0;

    virtual Unsubscribe subscribe(NetListener *listener) = 0;

    /// Stop the worker, close the socket and drop every listener. Idempotent.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::socket
