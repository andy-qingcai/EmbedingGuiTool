#pragma once

#include "tools/autotest/application/Facade.h"
#include "tools/autotest/application/Ports.h"
#include "tools/autotest/application/Runtime.h"

#include <memory>

namespace egt::autotest {

/// Owns the runtime, the current source and the owned-session rule. Every
/// method is called on the GUI thread; synchronous validation failures throw
/// AutotestError subclasses with Chinese messages.
class AutotestService final : public AutotestApi {
public:
    AutotestService(SerialAutomationPort *port, ReportFactory reportFactory);
    ~AutotestService() override;

    QList<SourceChoice> listSessions() override;
    bool isEndpointBusy(const QString &endpoint) override;
    QString openSerial(const QString &endpoint, int baudRate = 115200,
                       const QString &label = QString()) override;
    void attach(const QString &sessionId) override;
    void detach(bool force = false) override;
    TestPlan loadPlan(const QString &text) override;
    void start(const QString &planText, int repeat = 1, bool stopOnFail = true) override;
    void stop() override;
    RunSnapshot snapshot() override;
    QList<StepResult> results() override;
    Unsubscribe subscribe(AutotestListener *listener) override;
    void shutdown(double timeoutS = 3.0) override;

private:
    void requireAlive() const;
    void requireIdle();
    void releaseOwned();
    void closeQuietly(const QString &sessionId);

    SerialAutomationPort *m_port = nullptr;
    std::unique_ptr<AutotestRuntime> m_runtime;
    QString m_sourceId;
    QString m_sourceLabel;
    bool m_hasSource = false;
    bool m_owned = false;
    bool m_shutDown = false;
};

} // namespace egt::autotest
