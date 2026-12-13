#pragma once

#include "tools/svd/application/Dtos.h"
#include "tools/svd/domain/Query.h"

#include <QString>

namespace egt::svd {

/// Observer of the SVD session. Callbacks run on the thread that owns the
/// service (the GUI thread in the workbench); implementations may update
/// widgets directly. They must not call back into the api.
class ISvdListener {
public:
    virtual ~ISvdListener() = default;

    virtual void onSnapshot(const SvdSnapshotPtr &snapshot) = 0;
};

/// The only application-layer facade the SVD display may talk to.
///
/// Threading contract
/// ------------------
/// * `load` is asynchronous: it checks the path synchronously, publishes a
///   Loading snapshot, and parses on one `svd-worker` thread. The outcome is
///   marshalled back to the service's thread before listeners are called.
/// * `snapshot` / `decode` / `lookupAddress` / `diff` are safe from any thread.
///   Queries run against the last successfully loaded device, so the tables
///   stay usable while a new file is parsed or after a failed load.
/// * `subscribe` / `unsubscribe` are called on the service's thread (the GUI
///   thread). Because callbacks are also delivered there, an unsubscribe can
///   never race a callback for the same listener.
/// * `shutdown` is idempotent and not restartable; requests after it fail with
///   "SVD 服务已关闭".
class ISvdApi {
public:
    virtual ~ISvdApi() = default;

    /// Read and parse `path` asynchronously. Returns false with a Chinese
    /// `error` for an empty path or after shutdown.
    virtual bool load(const QString &path, QString *error = nullptr) = 0;

    virtual SvdSnapshotPtr snapshot() const = 0;

    virtual DecodeOutcome decode(const QString &peripheral, const QString &reg,
                                 const QString &valueText) const = 0;
    virtual AddressOutcome lookupAddress(const QString &addressText) const = 0;
    virtual DiffOutcome diff(const QString &peripheral, const QString &reg,
                             const QString &oldText, const QString &newText) const = 0;

    virtual void subscribe(ISvdListener *listener) = 0;
    virtual void unsubscribe(ISvdListener *listener) = 0;

    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::svd
