#pragma once

#include "tools/qlog/application/QlogTypes.h"

namespace egt::qlog {

/// Observer of the decode session. Every callback runs on the qlog worker
/// thread: implementations must only enqueue and return; they must not touch
/// widgets or call back into the service.
class QlogListener {
public:
    virtual ~QlogListener() = default;

    /// State, counters, filter result or error changed.
    virtual void onSnapshot(const QlogSnapshotPtr &snapshot) = 0;
    /// A decode is running; throttled by the worker.
    virtual void onProgress(const QlogSnapshotPtr &snapshot) = 0;
};

/// Use cases of the QuickLog context, as seen by the display.
///
/// Threading contract: one `qlog-worker` thread owns the dictionary, the
/// parser and the kept records. `open`, `setFilter` and `exportDictionary`
/// are asynchronous: arguments are checked synchronously (false + a sentence)
/// and the work happens on the worker; the outcome arrives through the
/// listener and the snapshot. A decode still running is abandoned when
/// another open is requested. `snapshot` and `shutdown` block briefly and are
/// safe from any thread; `snapshot` keeps answering after shutdown.
class QlogApi {
public:
    virtual ~QlogApi() = default;

    /// Load the dictionary (`dictionaryJsonPath` wins when both are given)
    /// and decode `streamPath` when it is not empty. Returns false with
    /// `error` for invalid arguments or after shutdown.
    virtual bool open(const QString &elfPath, const QString &dictionaryJsonPath,
                      const QString &streamPath, const ProtocolConfig &config,
                      QString *error) = 0;

    /// Restrict the rows the next snapshots carry (asynchronously). Returns
    /// false with `error` for an unknown severity or a text too long; the
    /// current filter stays then.
    virtual bool setFilter(const QlogFilter &filter, QString *error) = 0;

    /// Write the current dictionary as JSON on the worker.
    virtual bool exportDictionary(const QString &path, QString *error) = 0;

    virtual QlogSnapshotPtr snapshot() const = 0;

    /// Register/unregister on the GUI thread. `unsubscribe` returns only after
    /// no callback is in flight for this listener.
    virtual void subscribe(QlogListener *listener) = 0;
    virtual void unsubscribe(QlogListener *listener) = 0;

    /// Stop the worker and drop every listener. Idempotent.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::qlog
