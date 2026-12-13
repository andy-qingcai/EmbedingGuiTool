#pragma once

#include "tools/probe/application/Dtos.h"
#include "tools/probe/domain/ProbeTypes.h"

#include <functional>

namespace egt::probe {

/// Observer of the probe tool. Callbacks arrive on the thread that runs the
/// process runtime (the GUI thread in the workbench); the presentation bridge
/// enqueues them before touching widgets.
class ProbeListener {
public:
    virtual ~ProbeListener() = default;
    virtual void onSnapshot(const ProbeSnapshot &snapshot) = 0;
    virtual void onLog(const ProbeLogEvent &event) = 0;
};

using ProbeUnsubscribe = std::function<void()>;

/// Use cases of the debug-probe context, as seen by the display.
///
/// * `startServer` / `flash` validate synchronously and throw
///   std::runtime_error with a Chinese sentence when the configuration or the
///   current state is wrong; the process then runs asynchronously and its
///   state/log/finish events arrive through `ProbeListener`.
/// * `stopServer` is asynchronous: the runtime terminates, then kills.
/// * Nothing is launched until one of these methods is called. Activation,
///   construction and `snapshot()` start no process and write no file.
class ProbeApi {
public:
    virtual ~ProbeApi() = default;

    virtual void startServer(const ProbeConfig &config) = 0;
    virtual void stopServer() = 0;
    virtual void flash(const ProbeConfig &config) = 0;

    virtual ProbeSnapshot snapshot() const = 0;
    virtual void subscribe(ProbeListener *listener) = 0;
    virtual void unsubscribe(ProbeListener *listener) = 0;

    /// Stop both processes and drop every listener. Idempotent.
    virtual void shutdown(int timeoutMs = 3000) = 0;
};

} // namespace egt::probe
