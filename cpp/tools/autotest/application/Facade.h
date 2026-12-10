#pragma once

#include "tools/autotest/application/Dtos.h"
#include "tools/autotest/application/Ports.h"
#include "tools/autotest/domain/Plan.h"

#include <QList>

#include <functional>

namespace egt::autotest {

using Unsubscribe = std::function<void()>;

/// The one application-layer facade the automation display may talk to.
///
/// Threading contract: start/stop/attach/detach/openSerial validate on the
/// caller's thread and then hand the run to the autotest-worker thread.
/// Progress, verdicts and transcript lines arrive through the listener on the
/// worker thread; the display bridges them with a queued Qt timer.
/// snapshot/results/subscribe are safe from any thread; shutdown is idempotent.
class AutotestApi {
public:
    virtual ~AutotestApi() = default;

    virtual QList<SourceChoice> listSessions() = 0;
    virtual bool isEndpointBusy(const QString &endpoint) = 0;

    /// Open a session through the serial service and attach to it. The session
    /// is closed by this tool when it detaches or shuts down.
    virtual QString openSerial(const QString &endpoint, int baudRate = 115200,
                               const QString &label = QString())
        = 0;

    /// Use an existing serial session; the serial tool keeps ownership.
    virtual void attach(const QString &sessionId) = 0;

    /// Stop using the current session; an owned one is closed. `force` stops a
    /// running plan first (used when the pane closes mid-run).
    virtual void detach(bool force = false) = 0;

    /// Validate and return a plan; throws PlanError with a Chinese message.
    virtual TestPlan loadPlan(const QString &text) = 0;

    /// Validate and start a run on the current source.
    virtual void start(const QString &planText, int repeat = 1, bool stopOnFail = true) = 0;

    /// Ask the run to stop; idempotent.
    virtual void stop() = 0;

    virtual RunSnapshot snapshot() = 0;
    virtual QList<StepResult> results() = 0;
    virtual Unsubscribe subscribe(AutotestListener *listener) = 0;

    /// Stop the worker and close an owned session. Idempotent.
    virtual void shutdown(double timeoutS = 3.0) = 0;
};

} // namespace egt::autotest
