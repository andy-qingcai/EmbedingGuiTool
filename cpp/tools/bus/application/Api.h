#pragma once

#include "tools/bus/application/Types.h"

namespace egt::bus {

/// Observer of the bus session. `onSnapshot` may run on the bus worker thread:
/// implementations must only enqueue and return; they must not touch widgets
/// or call back into the service.
class IBusListener {
public:
    virtual ~IBusListener() = default;
    virtual void onSnapshot(const BusSnapshotPtr &snapshot) = 0;
};

/// The only application facade the bus display may talk to.
///
/// Threading contract:
/// * One `bus-worker` thread owns the file read, the parsed Capture and the
///   decoders. `loadFile` and `decode` validate their request synchronously
///   and post it to a bounded queue; both return false with a Chinese sentence
///   for a refused request. The outcome arrives through `onSnapshot`.
/// * `loadFile` supersedes a queued load; `decode` supersedes a queued decode.
/// * `snapshot` / `subscribe` / `unsubscribe` / `shutdown` are safe from any
///   thread. `shutdown` is idempotent and not restartable.
/// * A failed load or decode keeps the previous capture/events and reports the
///   reason in the snapshot's `error`.
class IBusApi {
public:
    virtual ~IBusApi() = default;

    /// Read and parse a logic capture asynchronously with auto-detection:
    /// the first non-blank line decides between VCD and CSV.
    virtual bool loadFile(const QString &path, QString *error = nullptr) = 0;

    /// Read and parse with an explicit import format. Auto still detects from
    /// the content; Csv/Vcd force one parser and report the format's own
    /// line-aware error when the file does not match.
    virtual bool loadFile(const QString &path, CaptureFormat format,
                          QString *error = nullptr) = 0;

    /// Decode the currently loaded capture with `config` asynchronously.
    /// Refused while a load is running or when no capture is loaded; an invalid
    /// configuration or a channel missing from the capture is refused too.
    virtual bool decode(const BusDecodeConfig &config, QString *error = nullptr) = 0;

    /// Request-DTO convenience overload; forwards to the virtual call above.
    bool decode(const BusDecodeRequest &request, QString *error = nullptr)
    {
        return decode(request.config, error);
    }

    virtual BusSnapshotPtr snapshot() const = 0;

    virtual void subscribe(IBusListener *listener) = 0;
    virtual void unsubscribe(IBusListener *listener) = 0;

    /// Stop the worker and drop every listener. Idempotent; not restartable.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::bus
