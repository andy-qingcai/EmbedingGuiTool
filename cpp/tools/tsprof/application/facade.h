#pragma once

#include "tools/tsprof/application/dtos.h"

#include <QString>

namespace egt::tsprof {

/// Observer of the timestamp session. `onSnapshot` runs on the tsprof worker
/// thread: implementations must only enqueue and return; they must not touch
/// widgets or call back into the service.
class ITsprofListener {
public:
    virtual ~ITsprofListener() = default;

    virtual void onSnapshot(const TsprofSnapshot &snapshot) = 0;
};

/// The only application-layer facade the timestamp display may talk to.
///
/// Threading contract
/// ------------------
/// * One `tsprof-worker` thread owns the file read, the decoder and the
///   analysis. It is the only thread that publishes snapshots; listeners are
///   called there (or on the requesting thread for the immediate "loading"
///   snapshot).
/// * `loadFile` checks its argument synchronously, posts the read to a bounded
///   queue, and returns false with a Chinese `error` for a refused request.
/// * `snapshot` / `subscribe` / `unsubscribe` / `shutdown` are safe from any
///   thread. `shutdown` is idempotent and not restartable; a request after it
///   returns false with "时间戳剖析服务已关闭".
/// * A failed read or a malformed session header keeps the previous report and
///   reports the reason in the snapshot's `error`.
class ITsprofApi {
public:
    virtual ~ITsprofApi() = default;

    /// Read and decode a `.tstr` file asynchronously.
    virtual bool loadFile(const QString &path, QString *error = nullptr) = 0;

    virtual TsprofSnapshot snapshot() const = 0;

    /// Deliver every published snapshot to `listener`; the listener must
    /// outlive the subscription (call unsubscribe before destroying it).
    virtual void subscribe(ITsprofListener *listener) = 0;
    virtual void unsubscribe(ITsprofListener *listener) = 0;

    /// Stop the worker and drop every listener. Idempotent; not restartable.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::tsprof
