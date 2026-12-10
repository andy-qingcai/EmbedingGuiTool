#pragma once

#include "tools/firmware/application/dtos.h"

#include <QString>

namespace egt::firmware {

/// Observer of the firmware session. `onSnapshot` runs on the worker thread.
///
/// A listener must return quickly and must not touch widgets. It must not call
/// the request methods of the api from inside the callback either: snapshots
/// are published in revision order, which serializes those calls.
class IFirmwareListener {
public:
    virtual ~IFirmwareListener() = default;

    virtual void onSnapshot(const FirmwareSnapshot &snapshot) = 0;
};

/// The only application-layer facade the firmware display may talk to.
///
/// Threading contract
/// ------------------
/// * One `firmware-worker` thread owns the file reads and the parsers. It is
///   the only thread that publishes snapshots; listeners are called there.
/// * `loadElf` / `loadMap` / `compare` check their argument synchronously and
///   post the read; the outcome arrives through the listener and the snapshot.
///   They return false with a Chinese `error` for a refused request.
/// * `snapshot` / `subscribe` / `unsubscribe` / `shutdown` are safe from any
///   thread. `shutdown` is idempotent and not restartable; a request after it
///   returns false with "固件分析服务已关闭".
/// * The last successful report stays in the snapshot while a new file is read
///   or after a failed read; `error` says what went wrong and `pending*` says
///   what is in flight.
/// * `compare` reads a baseline for the *current* report. The baseline report
///   and the computed diff stay in the snapshot until `clearBaseline` or until
///   a new current report loads successfully. A failed read leaves the
///   previous baseline and diff in place, exactly like a failed current read
///   leaves the old report.
class IFirmwareApi {
public:
    virtual ~IFirmwareApi() = default;

    /// Read and parse an ELF file asynchronously.
    virtual bool loadElf(const QString &path, QString *error = nullptr) = 0;

    /// Read and parse a GNU ld map file asynchronously; same rules as loadElf.
    virtual bool loadMap(const QString &path, QString *error = nullptr) = 0;

    /// Read `path` as the baseline of the current report and diff the two.
    /// Refused synchronously when no current report is loaded or the path is
    /// empty.
    virtual bool compare(const QString &path, QString *error = nullptr) = 0;

    /// Drop the baseline report and its diff asynchronously.
    virtual bool clearBaseline(QString *error = nullptr) = 0;

    virtual FirmwareSnapshot snapshot() const = 0;

    /// Deliver every published snapshot to `listener`; the listener must
    /// outlive the subscription (call unsubscribe before destroying it).
    virtual void subscribe(IFirmwareListener *listener) = 0;
    virtual void unsubscribe(IFirmwareListener *listener) = 0;

    /// Stop the worker and drop every listener. Idempotent; not restartable.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::firmware
