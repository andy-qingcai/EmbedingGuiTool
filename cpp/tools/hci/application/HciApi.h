#pragma once

#include "tools/hci/application/HciTypes.h"

namespace egt::hci {

/// Observer of the log session. Every callback runs on the hci worker thread:
/// implementations must only enqueue and return; they must not touch widgets
/// or call back into the service.
class HciListener {
public:
    virtual ~HciListener() = default;

    /// State, counters, filter result or error changed.
    virtual void onSnapshot(const HciSnapshotPtr &snapshot) = 0;
    /// A load is running; throttled by the worker.
    virtual void onProgress(const HciSnapshotPtr &snapshot) = 0;
};

/// Use cases of the HCI-log context, as seen by the display.
///
/// Threading contract: one hci-worker thread owns the parsed log and the
/// current filter. `load` and `setFilter` are asynchronous: arguments are
/// checked synchronously (returning false + a sentence) and the work happens
/// on the worker; the outcome arrives through the listener and the snapshot.
/// A load that is still running is abandoned when another one is requested.
/// `snapshot`, `record` and `shutdown` block briefly and are safe from any
/// thread; `snapshot` keeps answering after shutdown.
class HciApi {
public:
    virtual ~HciApi() = default;

    /// Read and parse `path` (asynchronously; `loading` says when done).
    /// Returns false with `error` for an empty path or after shutdown.
    virtual bool load(const QString &path, QString *error) = 0;
    /// Read every file in `directory` and merge them into one log.
    virtual bool loadFolder(const QString &directory, QString *error) = 0;

    /// Restrict the rows the next snapshots carry (asynchronously). Returns
    /// false with `error` for an unknown kind/direction or a text too long;
    /// the current filter stays then.
    virtual bool setFilter(const HciFilter &filter, QString *error) = 0;

    virtual HciSnapshotPtr snapshot() const = 0;

    /// Record `index` of the current log, decoded. Status Missing when no log
    /// is loaded or the index is outside it; Invalid for a negative index.
    virtual HciRecordResult record(int index) const = 0;

    /// Register/unregister on the GUI thread. `unsubscribe` returns only after
    /// no callback is in flight for this listener.
    virtual void subscribe(HciListener *listener) = 0;
    virtual void unsubscribe(HciListener *listener) = 0;

    /// Stop the worker and drop every listener. Idempotent.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::hci
