#pragma once

#include "application/RttDtos.h"

#include <QString>

#include <functional>
#include <memory>

namespace egt::rtt {

//: J-Link GDB Server's default listen address.
inline constexpr char DefaultHost[] = "127.0.0.1";
inline constexpr int DefaultPort = 2331;

//: Cortex-M SRAM typically starts here; the control block is somewhere in it.
inline constexpr quint64 DefaultScanStart = 0x20000000ULL;
inline constexpr int DefaultScanSize = 0x20000;

//: A scan reads the whole range over GDB; keep a mistaken input bounded.
inline constexpr int MaxScanBytes = 4 << 20;

//: How much one up channel may hand over per poll (the rest waits for the next).
inline constexpr int ReadChunkBytes = 4096;

/// Observer of the RTT session. All methods are called on the rtt-worker thread.
/// Callbacks must return quickly, must not touch widgets and must not make a
/// blocking request (``disconnect`` / ``shutdown``).
class RttListener {
public:
    virtual ~RttListener() = default;

    /// Bytes read from one up channel; already consumed on the target.
    virtual void onData(const RttDataEvent &event) = 0;

    /// State, channels, the control block or the last error changed.
    virtual void onSnapshot(const RttSnapshot &snapshot) = 0;

    /// Counters refreshed while data arrives; throttled to a few hertz.
    virtual void onStats(const RttSnapshot &snapshot) = 0;

    /// A human-readable line about what the worker just did or failed to do.
    virtual void onLog(const RttLogEvent &event) = 0;
};

using RttUnsubscribe = std::function<void()>;

/// Outcome of a synchronous facade request. A refusal is returned, never
/// thrown out of the facade: a Qt slot must not let an exception escape.
struct RttRequestResult {
    enum class Status {
        Ok,
        InvalidArgument,
        NotConnected,
        NotScanned,
        NoChannel,
        Shutdown,
        Failed,
    };

    Status status = Status::Ok;
    QString message;

    bool ok() const { return status == Status::Ok; }
    explicit operator bool() const { return ok(); }

    static RttRequestResult success() { return {}; }
    static RttRequestResult failure(Status status, QString message)
    {
        return RttRequestResult{status, std::move(message)};
    }
    static RttRequestResult failure(QString message)
    {
        return RttRequestResult{Status::Failed, std::move(message)};
    }
};

/// Use cases of the RTT context, as seen by the display.
///
/// Threading contract:
/// * One rtt-worker thread owns the GDB session and the RTT control block it
///   found. Nothing else reads or writes the socket.
/// * ``connect`` / ``scan`` / ``startStreaming`` / ``stopStreaming`` / ``write``
///   are asynchronous requests: arguments and preconditions are checked
///   synchronously (returning a refusal), the work happens on the worker, and
///   the outcome arrives through the listener and the snapshot. ``disconnect``
///   is synchronous (it waits briefly for the socket to close).
/// * ``snapshot`` / ``subscribe`` / ``shutdown`` are safe from any thread.
///
/// Nothing here acts on a debug probe: the tool only opens a TCP connection to
/// a GDB Server the user is already running, and only when the user asks.
class RttApi {
public:
    virtual ~RttApi() = default;

    // ---- connection ---------------------------------------------------------
    /// Connect to a GDB Server asynchronously. A server that cannot be reached,
    /// refuses the handshake or closes during it is reported through
    /// ``snapshot().hasError`` (state Error); nothing reconnects by itself.
    virtual RttRequestResult connect(const QString &host, int port) = 0;

    /// Stop streaming and close the GDB session, waiting briefly for the
    /// worker. Idempotent.
    virtual RttRequestResult disconnect() = 0;

    // ---- control block ------------------------------------------------------
    /// Scan target memory for the RTT control block, asynchronously.
    virtual RttRequestResult scan(quint64 start, int size) = 0;

    /// Poll the up buffers until ``stopStreaming`` / ``disconnect``.
    virtual RttRequestResult startStreaming() = 0;

    /// Stop polling; the session and the channel list stay.
    virtual RttRequestResult stopStreaming() = 0;

    // ---- down buffer --------------------------------------------------------
    /// Queue a write into down channel ``channel``; as much as fits is written.
    virtual RttRequestResult write(int channel, const QByteArray &data) = 0;

    // ---- observation --------------------------------------------------------
    virtual RttSnapshot snapshot() const = 0;
    virtual RttUnsubscribe subscribe(RttListener *listener) = 0;

    /// Stop the worker thread, close the session, drop every listener.
    /// Idempotent and safe to call again.
    virtual void shutdown(int timeoutMs = 3000) = 0;
};

} // namespace egt::rtt
