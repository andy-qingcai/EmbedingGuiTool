#pragma once

#include "tools/autotest/application/Facade.h"
#include "tools/autotest/application/Ports.h"
#include "tools/autotest/domain/Matching.h"
#include "tools/autotest/domain/Plan.h"
#include "tools/autotest/domain/Report.h"
#include "tools/autotest/domain/Variables.h"

#include <QMutex>
#include <QString>

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace egt::autotest {

/// The automation worker: one run at a time, on its own `autotest-worker`
/// thread. The worker owns the plan execution state, the per-step response
/// buffer and the report writer. Serial bytes arrive through the listener (on
/// the serial tool's worker threads) and are only enqueued here. A bounded
/// pending-event count keeps a chatty device from growing memory without limit.
class AutotestRuntime final : public SerialEventListener {
public:
    AutotestRuntime(SerialAutomationPort *port, ReportFactory reportFactory);
    ~AutotestRuntime() override;

    // Commands (GUI thread).
    void attach(const QString &sessionId, const QString &label);
    void detach();
    void start(const TestPlan &plan, const QString &planText, int repeat, bool stopOnFail);
    void stop();
    void shutdown(double timeoutS = 3.0);

    // Observation (any thread).
    RunSnapshot snapshot() const;
    QList<StepResult> results() const;
    Unsubscribe subscribe(AutotestListener *listener);

    // SerialEventListener (serial worker threads): enqueue only.
    void onSerialEvent(const SerialEvent &event) override;

private:
    enum class CommandType { Attach, Detach, Start, Stop, Shutdown };

    struct Command {
        CommandType type = CommandType::Stop;
        QString sessionId;
        QString label;
        TestPlan plan;
        QString planText;
        int repeat = 1;
        bool stopOnFail = true;
    };

    struct Item {
        enum class Kind { Command, Serial };
        Kind kind = Kind::Command;
        Command command;
        SerialEvent event;
    };

    struct RunContext {
        const TestPlan *plan = nullptr;
        int iteration = 1;
        QString sourceId;
        ReportPort *report = nullptr;
        QHash<QString, SavedValue> variables;
        bool stopOnFail = true;
        int passed = 0;
        int failed = 0;
        int executed = 0;
    };

    struct StopRun {};
    struct FailStop {};

    void loop();
    void run(const Command &command);
    void executeBlock(const std::vector<Step> &steps, RunContext &context,
                      const QString &prefix);
    StepResult executeAction(const Step &step, RunContext &context, const QString &path,
                             int index);
    QByteArray resolveSend(const Step &step, const RunContext &context);
    void saveAndCheck(const Step &step, const QByteArray &received, RunContext &context);
    bool waitForMatch(const Step &step, const QString &encoding, const QString &sourceId,
                      ResponseBuffer &buffer, ReportPort *report, qint64 requiredBytes);
    void delay(double seconds, const QString &sourceId, ReportPort *report);
    bool consume(const SerialEvent &event, const QString &sourceId, ResponseBuffer *buffer,
                 ReportPort *report, const QString &encoding);
    bool nextItem(Item *item, double timeoutSeconds);

    void pushCommand(const Command &command);
    void recordResult(const StepResult &result);
    void transcript(SerialDirection direction, const QByteArray &data, ReportPort *report,
                    qint64 wallNs = 0);
    void setSnapshot(const std::function<void(RunSnapshot &)> &changes);
    QList<AutotestListener *> listenersSnapshot() const;
    void notifySnapshot(const RunSnapshot &snapshot);
    void notifyResult(const StepResult &result);
    void notifyTranscript(const TranscriptEntry &entry);

    static qint64 wallNowNs();
    static qint64 monotonicNowNs();
    static qint64 elapsedMs(qint64 startedNs);

    SerialAutomationPort *m_port = nullptr;
    ReportFactory m_reportFactory;

    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    std::deque<Item> m_items;
    int m_pendingSerial = 0;
    QList<AutotestListener *> m_listeners;
    RunSnapshot m_snapshot;
    std::deque<StepResult> m_results;
    int m_droppedResults = 0;
    int m_droppedEvents = 0;
    bool m_shutdownRequested = false;

    std::thread m_thread;
};

} // namespace egt::autotest
