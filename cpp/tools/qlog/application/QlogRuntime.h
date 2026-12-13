#pragma once

#include "tools/qlog/application/QlogApi.h"
#include "tools/qlog/application/QlogPorts.h"

#include <memory>
#include <thread>

namespace egt::qlog {

struct QlogRuntimeOptions {
    qint64 maxStreamBytes = kMaxStreamBytes;
    int maxRecords = kMaxRecords;
    int maxRows = kMaxRows;
    int progressIntervalMs = 250;
    /// Publish progress after this many decoded frames at the latest.
    int progressEvery = 4000;
    /// Stream bytes handed to the parser per feed.
    int chunkBytes = 64 * 1024;
    /// Upper bound on the records one feed may return.
    int maxRecordsPerFeed = 4096;
};

struct QlogRuntimeState;

/// The QuickLog worker: one `qlog-worker` thread that owns the dictionary, the
/// stream parser and the kept records.
///
/// A non-reentrant mutex guards the command queue, the published snapshot and
/// the listener list. The long work (dictionary load, file read, parsing)
/// happens outside it; only the short publish steps take the lock. Listeners
/// are never called while it is held. Rows are selected on the worker: the
/// display receives the first maxRows matches and the total count, never the
/// whole stream.
class QlogRuntime {
public:
    QlogRuntime(std::shared_ptr<QlogFilePort> filePort,
                std::shared_ptr<QlogDictionaryPort> dictionaryPort,
                QlogRuntimeOptions options = {});
    ~QlogRuntime();

    QlogRuntime(const QlogRuntime &) = delete;
    QlogRuntime &operator=(const QlogRuntime &) = delete;

    void postOpen(const QString &elfPath, const QString &dictionaryJsonPath,
                  const QString &streamPath, const ProtocolConfig &config);
    void postFilter(const QlogFilter &filter);
    void postExportDictionary(const QString &path);

    QlogSnapshotPtr snapshot() const;

    void addListener(QlogListener *listener);
    /// Returns only after no callback is in flight for `listener`.
    void removeListener(QlogListener *listener);
    void dropListeners();

    /// Ask the worker to exit and wait up to `timeoutSeconds`; true when it
    /// ended in time. The runtime stays usable for snapshots either way.
    bool stop(double timeoutSeconds);

private:
    std::shared_ptr<QlogRuntimeState> m_state;
    std::thread m_thread;
};

} // namespace egt::qlog
