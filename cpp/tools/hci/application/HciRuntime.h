#pragma once

#include "tools/hci/application/HciApi.h"
#include "tools/hci/application/HciPorts.h"

#include <memory>
#include <thread>

namespace egt::hci {

struct HciRuntimeOptions {
    qint64 maxFileBytes = kDefaultMaxFileBytes;
    qint64 maxFolderBytes = kDefaultMaxFolderBytes;
    int maxRows = kMaxRows;
    int progressIntervalMs = 250;
    int progressEvery = 2000;
};

struct HciRuntimeState;

/// The HCI-log worker: one `hci-worker` thread that owns the parsed log.
///
/// A non-reentrant mutex guards the command queue, the worker's state and the
/// published snapshot; other threads take it only to post a command or read
/// the snapshot. Listeners are never called while it is held, and a long parse
/// or filter runs outside it - only the short publish steps take the lock.
///
/// The command queue is bounded by construction: a newer load supersedes a
/// queued one and a newer filter supersedes a queued filter, so the queue
/// holds at most one of each plus the running command. A load that is still
/// reading notices a newer one (or a shutdown) through the parse progress
/// callback and gives up. Rows are selected on the worker: the display
/// receives the first maxRows matches and the total count, never the log.
class HciRuntime {
public:
    explicit HciRuntime(std::shared_ptr<HciFilePort> port,
                        HciRuntimeOptions options = {});
    ~HciRuntime();

    HciRuntime(const HciRuntime &) = delete;
    HciRuntime &operator=(const HciRuntime &) = delete;

    void postLoad(const QString &path);
    void postLoadFolder(const QString &directory);
    void postFilter(const HciFilter &filter);

    HciSnapshotPtr snapshot() const;
    HciRecordResult record(int index) const;

    void addListener(HciListener *listener);
    /// Returns only after no callback is in flight for `listener`.
    void removeListener(HciListener *listener);
    void dropListeners();

    /// Ask the worker to exit and wait up to `timeoutSeconds`; true when it
    /// ended in time. The runtime stays usable for snapshots either way.
    bool stop(double timeoutSeconds);

private:
    std::shared_ptr<HciRuntimeState> m_state;
    std::thread m_thread;
};

} // namespace egt::hci
