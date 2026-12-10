#include "tools/autotest/application/Runtime.h"

#include "tools/autotest/application/Messages.h"
#include "tools/autotest/domain/TextCodec.h"

#include <QDateTime>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace egt::autotest {
namespace {

constexpr int MAX_RESULTS = 10000;
constexpr int MAX_PENDING_EVENTS = 4096;
constexpr double POLL_SECONDS = 0.02;

QString exceptionText(const std::exception &error)
{
    return QString::fromStdString(error.what());
}

} // namespace

AutotestRuntime::AutotestRuntime(SerialAutomationPort *port, ReportFactory reportFactory)
    : m_port(port), m_reportFactory(std::move(reportFactory)), m_thread([this]() { loop(); })
{
}

AutotestRuntime::~AutotestRuntime()
{
    shutdown();
}

void AutotestRuntime::attach(const QString &sessionId, const QString &label)
{
    Command command;
    command.type = CommandType::Attach;
    command.sessionId = sessionId;
    command.label = label;
    pushCommand(command);
}

void AutotestRuntime::detach()
{
    Command command;
    command.type = CommandType::Detach;
    pushCommand(command);
}

void AutotestRuntime::start(const TestPlan &plan, const QString &planText, int repeat,
                            bool stopOnFail)
{
    Command command;
    command.type = CommandType::Start;
    command.plan = plan;
    command.planText = planText;
    command.repeat = repeat;
    command.stopOnFail = stopOnFail;
    pushCommand(command);
}

void AutotestRuntime::stop()
{
    Command command;
    command.type = CommandType::Stop;
    pushCommand(command);
}

void AutotestRuntime::shutdown(double timeoutS)
{
    Q_UNUSED(timeoutS);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutdownRequested) {
            // A shutdown may already be queued; still make sure the thread is gone.
            if (!m_thread.joinable()) {
                return;
            }
        }
        m_shutdownRequested = true;
    }
    Command command;
    command.type = CommandType::Shutdown;
    pushCommand(command);
    if (m_thread.joinable() && std::this_thread::get_id() != m_thread.get_id()) {
        m_thread.join();
    }
}

RunSnapshot AutotestRuntime::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

QList<StepResult> AutotestRuntime::results() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<StepResult> copy;
    copy.reserve(static_cast<qsizetype>(m_results.size()));
    for (const StepResult &result : m_results) {
        copy.append(result);
    }
    return copy;
}

Unsubscribe AutotestRuntime::subscribe(AutotestListener *listener)
{
    if (listener == nullptr) {
        return {};
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_listeners.contains(listener)) {
            m_listeners.append(listener);
        }
    }
    return [this, listener]() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_listeners.removeAll(listener);
    };
}

void AutotestRuntime::onSerialEvent(const SerialEvent &event)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shutdownRequested) {
        return;
    }
    if (m_pendingSerial >= MAX_PENDING_EVENTS) {
        ++m_droppedEvents;
        return;
    }
    Item item;
    item.kind = Item::Kind::Serial;
    item.event = event;
    m_items.push_back(std::move(item));
    ++m_pendingSerial;
    m_condition.notify_one();
}

void AutotestRuntime::pushCommand(const Command &command)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Item item;
        item.kind = Item::Kind::Command;
        item.command = command;
        m_items.push_back(std::move(item));
    }
    m_condition.notify_one();
}

void AutotestRuntime::loop()
{
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            // A shutdown command may have been consumed by a wait loop (which
            // aborts the run); the worker must still leave.
            if (m_shutdownRequested) {
                return;
            }
        }
        Item item;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_condition.wait(lock, [this]() { return !m_items.empty(); });
            item = std::move(m_items.front());
            m_items.pop_front();
            if (item.kind == Item::Kind::Serial) {
                --m_pendingSerial;
            }
        }
        if (item.kind != Item::Kind::Command) {
            continue;
        }
        switch (item.command.type) {
        case CommandType::Shutdown:
            return;
        case CommandType::Attach:
            setSnapshot([&item](RunSnapshot &snapshot) {
                snapshot.sourceId = item.command.sessionId;
                snapshot.sourceLabel = item.command.label;
            });
            break;
        case CommandType::Detach:
            setSnapshot([](RunSnapshot &snapshot) {
                snapshot.sourceId = std::nullopt;
                snapshot.sourceLabel = std::nullopt;
            });
            break;
        case CommandType::Start:
            run(item.command);
            break;
        case CommandType::Stop:
            // Nothing to stop while idle.
            break;
        }
    }
}

void AutotestRuntime::run(const Command &command)
{
    const TestPlan &plan = command.plan;
    const std::optional<QString> sourceId = snapshot().sourceId;
    if (!sourceId.has_value() || sourceId->isEmpty()) {
        setSnapshot([](RunSnapshot &snapshot) {
            snapshot.state = RunState::Error;
            snapshot.error = messages::noSource();
        });
        return;
    }

    std::unique_ptr<ReportPort> report;
    try {
        report = m_reportFactory();
        if (!report) {
            throw std::runtime_error("报告写入器不可用");
        }
        report->begin(plan, command.planText);
    } catch (const std::exception &error) {
        if (report) {
            try {
                report->abort(exceptionText(error));
            } catch (...) {
            }
        }
        setSnapshot([&error](RunSnapshot &snapshot) {
            snapshot.state = RunState::Error;
            snapshot.error = messages::reportFailed(exceptionText(error));
        });
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_results.clear();
        m_droppedResults = 0;
        m_droppedEvents = 0;
    }
    const qint64 startedNs = wallNowNs();
    const int totalActions = countActions(plan.steps);
    bool stopped = false;
    bool stoppedEarly = false;
    std::optional<QString> error;
    RunContext context;
    context.plan = &plan;
    context.iteration = 1;
    context.sourceId = *sourceId;
    context.report = report.get();
    context.stopOnFail = command.stopOnFail;

    const QString reportDirectory = report->directory();
    setSnapshot([&](RunSnapshot &snapshot) {
        snapshot.state = RunState::Running;
        snapshot.planName = plan.name;
        snapshot.iteration = 1;
        snapshot.totalIterations = command.repeat;
        snapshot.stepIndex = 0;
        snapshot.totalSteps = totalActions;
        snapshot.currentStep.clear();
        snapshot.passed = 0;
        snapshot.failed = 0;
        snapshot.skipped = 0;
        snapshot.error = std::nullopt;
        snapshot.reportDir = reportDirectory.isEmpty()
            ? std::optional<QString>()
            : std::optional<QString>(reportDirectory);
        snapshot.startedNs = startedNs;
        snapshot.finishedNs = 0;
        snapshot.droppedResults = 0;
        snapshot.droppedEvents = 0;
    });

    try {
        for (int iteration = 1; iteration <= command.repeat; ++iteration) {
            context.iteration = iteration;
            setSnapshot([iteration](RunSnapshot &snapshot) { snapshot.iteration = iteration; });
            executeBlock(plan.steps, context, QString());
        }
    } catch (const FailStop &) {
        stoppedEarly = true;
    } catch (const StopRun &) {
        stopped = true;
        stoppedEarly = true;
    } catch (const std::exception &failure) {
        error = exceptionText(failure);
        stoppedEarly = true;
    } catch (...) {
        error = QStringLiteral("未知错误");
        stoppedEarly = true;
    }

    const int planned = totalActions * command.repeat;
    const int skipped = stoppedEarly ? std::max(0, planned - context.executed) : 0;
    const qint64 finishedNs = wallNowNs();
    RunSummary summary;
    summary.planName = plan.name;
    summary.startedNs = startedNs;
    summary.finishedNs = finishedNs;
    summary.passed = context.passed;
    summary.failed = context.failed;
    summary.skipped = skipped;
    summary.reportDir = reportDirectory;

    try {
        if (error.has_value()) {
            report->abort(*error);
        }
        report->finish(summary);
    } catch (const std::exception &failure) {
        error = messages::reportFailed(exceptionText(failure));
    }

    const RunState state = error.has_value()
        ? RunState::Error
        : (stopped ? RunState::Stopped : RunState::Finished);
    setSnapshot([&](RunSnapshot &snapshot) {
        snapshot.state = state;
        snapshot.error = error;
        snapshot.passed = context.passed;
        snapshot.failed = context.failed;
        snapshot.skipped = skipped;
        snapshot.finishedNs = finishedNs;
        snapshot.currentStep.clear();
    });
}

void AutotestRuntime::executeBlock(const std::vector<Step> &steps, RunContext &context,
                                   const QString &prefix)
{
    for (size_t index = 0; index < steps.size(); ++index) {
        const Step &step = steps[index];
        const QString path = QStringLiteral("%1%2").arg(prefix).arg(index + 1);
        if (step.kind == Step::Kind::Action) {
            setSnapshot([&](RunSnapshot &snapshot) {
                snapshot.stepIndex = context.executed;
                snapshot.currentStep = step.name;
            });
            const StepResult result =
                executeAction(step, context, path, context.executed);
            recordResult(result);
            context.report->append(result);
            ++context.executed;
            if (result.verdict == Verdict::Pass) {
                ++context.passed;
            } else {
                ++context.failed;
            }
            setSnapshot([&](RunSnapshot &snapshot) {
                snapshot.passed = context.passed;
                snapshot.failed = context.failed;
                snapshot.stepIndex = context.executed;
            });
            if (result.verdict == Verdict::Fail && context.stopOnFail
                && !step.continueOnFail) {
                throw FailStop{};
            }
        } else if (step.kind == Step::Kind::If) {
            setSnapshot([&](RunSnapshot &snapshot) { snapshot.currentStep = step.name; });
            const bool condition = conditionHolds(*step.condition, context.variables);
            const std::vector<Step> &branch = condition ? step.thenSteps : step.elseSteps;
            const QString label = condition ? QStringLiteral("then") : QStringLiteral("else");
            executeBlock(branch, context, path + QLatin1Char('.') + label + QLatin1Char('.'));
        } else {
            setSnapshot([&](RunSnapshot &snapshot) { snapshot.currentStep = step.name; });
            const int limit = step.times.has_value() ? *step.times : step.maxIterations;
            bool broke = false;
            for (int loopNo = 1; loopNo <= limit; ++loopNo) {
                if (step.whileCondition.has_value()
                    && !conditionHolds(*step.whileCondition, context.variables)) {
                    broke = true;
                    break;
                }
                executeBlock(step.steps, context,
                             QStringLiteral("%1.%2.").arg(path).arg(loopNo));
                if (step.intervalS > 0) {
                    delay(step.intervalS, context.sourceId, context.report);
                }
            }
            if (step.whileCondition.has_value() && !broke
                && conditionHolds(*step.whileCondition, context.variables)) {
                throw std::runtime_error(
                    QStringLiteral("循环「%1」超过 max_iterations=%2")
                        .arg(step.name)
                        .arg(step.maxIterations)
                        .toStdString());
            }
        }
    }
}

StepResult AutotestRuntime::executeAction(const Step &step, RunContext &context,
                                          const QString &path, int index)
{
    QByteArray payload;
    try {
        payload = resolveSend(step, context);
    } catch (const std::exception &failure) {
        const QString message =
            QStringLiteral("步骤「%1」发送内容无法解析：%2")
                .arg(step.name, exceptionText(failure));
        transcript(SerialDirection::Sys, message.toUtf8(), context.report);
        StepResult result;
        result.iteration = context.iteration;
        result.index = index;
        result.name = step.name;
        result.verdict = Verdict::Fail;
        result.attempts = 1;
        result.error = message;
        result.path = path;
        return result;
    }

    int attempts = 0;
    QByteArray lastReceived;
    std::optional<QString> lastError;
    const qint64 startedAll = monotonicNowNs();
    for (int attempt = 1; attempt <= step.retries + 1; ++attempt) {
        attempts = attempt;
        if (attempt == 1 && step.delayS > 0) {
            delay(step.delayS, context.sourceId, context.report);
        }
        ResponseBuffer buffer(step, context.plan->encoding);
        if (!payload.isEmpty()) {
            try {
                if (m_port != nullptr) {
                    m_port->send(context.sourceId, payload);
                }
            } catch (const std::exception &failure) {
                lastError = messages::sendFailed(step.name, exceptionText(failure));
                transcript(SerialDirection::Sys, lastError->toUtf8(), context.report);
                StepResult result;
                result.iteration = context.iteration;
                result.index = index;
                result.name = step.name;
                result.verdict = Verdict::Fail;
                result.attempts = attempts;
                result.elapsedMs = elapsedMs(startedAll);
                result.sent = payload;
                result.error = *lastError;
                result.path = path;
                return result;
            }
            transcript(SerialDirection::Tx, payload, context.report);
        }
        if (!step.hasExpectation()) {
            StepResult result;
            result.iteration = context.iteration;
            result.index = index;
            result.name = step.name;
            result.verdict = Verdict::Pass;
            result.attempts = attempts;
            result.elapsedMs = elapsedMs(startedAll);
            result.sent = payload;
            result.path = path;
            return result;
        }
        qint64 required = 0;
        if (step.save.has_value() && step.save->hexOffset.has_value()) {
            const qint64 offset = *step.save->hexOffset;
            const qint64 length = step.save->hexLength.value_or(0);
            // Required bytes larger than the bounded buffer can never arrive;
            // saturate instead of overflowing.
            required = offset > MAX_RESPONSE_BYTES ? MAX_RESPONSE_BYTES + 1
                                                   : offset + length;
        }
        const bool matched = waitForMatch(step, context.plan->encoding, context.sourceId,
                                          buffer, context.report, required);
        lastReceived = buffer.data();
        if (matched) {
            try {
                saveAndCheck(step, lastReceived, context);
            } catch (const ValueFormatError &failure) {
                lastError = QStringLiteral("步骤「%1」保存/断言失败：%2")
                                .arg(step.name, exceptionText(failure));
                transcript(SerialDirection::Sys, lastError->toUtf8(), context.report);
                if (attempt <= step.retries) {
                    continue;
                }
                StepResult result;
                result.iteration = context.iteration;
                result.index = index;
                result.name = step.name;
                result.verdict = Verdict::Fail;
                result.attempts = attempts;
                result.elapsedMs = elapsedMs(startedAll);
                result.sent = payload;
                result.received = lastReceived;
                result.error = *lastError;
                result.path = path;
                return result;
            }
            StepResult result;
            result.iteration = context.iteration;
            result.index = index;
            result.name = step.name;
            result.verdict = Verdict::Pass;
            result.attempts = attempts;
            result.elapsedMs = elapsedMs(startedAll);
            result.sent = payload;
            result.received = lastReceived;
            result.path = path;
            return result;
        }
        lastError = buffer.overflowed()
            ? messages::responseTooLarge(step.name)
            : QStringLiteral("步骤「%1」等待回复超时（%2 ms）")
                  .arg(step.name)
                  .arg(static_cast<int>(step.timeoutS * 1000));
        transcript(SerialDirection::Sys, lastError->toUtf8(), context.report);
    }

    StepResult result;
    result.iteration = context.iteration;
    result.index = index;
    result.name = step.name;
    result.verdict = Verdict::Fail;
    result.attempts = attempts;
    result.elapsedMs = elapsedMs(startedAll);
    result.sent = payload;
    result.received = lastReceived;
    result.error = lastError.value_or(QString());
    result.path = path;
    return result;
}

QByteArray AutotestRuntime::resolveSend(const Step &step, const RunContext &context)
{
    if (step.send.has_value()) {
        return *step.send;
    }
    if (step.sendText.has_value()) {
        const QString text = substituteText(*step.sendText, context.variables);
        QByteArray payload;
        QString error;
        if (!encodeText(text, context.plan->encoding, &payload, &error)) {
            throw ValueFormatError(
                QStringLiteral("发送文本无法用 %1 编码：%2")
                    .arg(context.plan->encoding, error)
                    .toStdString());
        }
        return payload;
    }
    if (step.sendHex.has_value()) {
        return parseHexTemplate(substituteHex(*step.sendHex, context.variables));
    }
    return {};
}

void AutotestRuntime::saveAndCheck(const Step &step, const QByteArray &received,
                                   RunContext &context)
{
    if (!step.save.has_value()) {
        return;
    }
    const SavedValue value = extractValue(*step.save, received, context.plan->encoding);
    if (step.assertions.has_value()) {
        checkAssertions(*step.save, value, step.assertions->minimum, step.assertions->maximum,
                        step.assertions->equals);
    }
    context.variables.insert(step.save->name, value);
}

bool AutotestRuntime::waitForMatch(const Step &step, const QString &encoding,
                                   const QString &sourceId, ResponseBuffer &buffer,
                                   ReportPort *report, qint64 requiredBytes)
{
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(step.timeoutS));
    for (;;) {
        const double remaining = std::chrono::duration<double>(
                                     deadline - std::chrono::steady_clock::now())
                                     .count();
        if (remaining <= 0) {
            return buffer.matches() && buffer.data().size() >= requiredBytes;
        }
        Item item;
        if (!nextItem(&item, std::min(POLL_SECONDS, remaining))) {
            continue;
        }
        if (item.kind == Item::Kind::Serial) {
            if (consume(item.event, sourceId, &buffer, report, encoding)
                && buffer.data().size() >= requiredBytes) {
                return true;
            }
            continue;
        }
        if (item.command.type == CommandType::Stop) {
            throw StopRun{};
        }
        if (item.command.type == CommandType::Shutdown) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_shutdownRequested = true;
            }
            throw StopRun{};
        }
        // Attach/detach/start while a step is waiting are ignored, like Python.
    }
}

void AutotestRuntime::delay(double seconds, const QString &sourceId, ReportPort *report)
{
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(seconds));
    for (;;) {
        const double remaining = std::chrono::duration<double>(
                                     deadline - std::chrono::steady_clock::now())
                                     .count();
        if (remaining <= 0) {
            return;
        }
        Item item;
        if (!nextItem(&item, std::min(POLL_SECONDS, remaining))) {
            continue;
        }
        if (item.kind == Item::Kind::Serial) {
            // Record what arrived during the delay, but do not match it: the
            // next step starts with a clean response buffer.
            consume(item.event, sourceId, nullptr, report, QStringLiteral("utf-8"));
            continue;
        }
        if (item.command.type == CommandType::Stop) {
            throw StopRun{};
        }
        if (item.command.type == CommandType::Shutdown) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_shutdownRequested = true;
            }
            throw StopRun{};
        }
    }
}

bool AutotestRuntime::consume(const SerialEvent &event, const QString &sourceId,
                              ResponseBuffer *buffer, ReportPort *report,
                              const QString &encoding)
{
    Q_UNUSED(encoding);
    if (event.sessionId != sourceId) {
        return false;
    }
    transcript(event.direction, event.data, report, event.wallNs);
    if (buffer != nullptr && event.direction == SerialDirection::Rx) {
        return buffer->feed(event.data);
    }
    return false;
}

bool AutotestRuntime::nextItem(Item *item, double timeoutSeconds)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    if (timeoutSeconds <= 0) {
        if (m_items.empty()) {
            return false;
        }
    } else if (!m_condition.wait_for(lock, std::chrono::duration<double>(timeoutSeconds),
                                     [this]() { return !m_items.empty(); })) {
        return false;
    }
    *item = std::move(m_items.front());
    m_items.pop_front();
    if (item->kind == Item::Kind::Serial) {
        --m_pendingSerial;
    }
    return true;
}

void AutotestRuntime::recordResult(const StepResult &result)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (static_cast<int>(m_results.size()) >= MAX_RESULTS) {
            m_results.pop_front();
            ++m_droppedResults;
        }
        m_results.push_back(result);
    }
    notifyResult(result);
}

void AutotestRuntime::transcript(SerialDirection direction, const QByteArray &data,
                                 ReportPort *report, qint64 wallNs)
{
    TranscriptEntry entry;
    entry.wallNs = wallNs != 0 ? wallNs : wallNowNs();
    entry.direction = direction;
    entry.data = data;
    try {
        if (report != nullptr) {
            report->transcript(entry);
        }
    } catch (...) {
        // A transcript failure is reported through the snapshot, not fatal.
    }
    notifyTranscript(entry);
}

void AutotestRuntime::setSnapshot(const std::function<void(RunSnapshot &)> &changes)
{
    RunSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_snapshot.revision;
        m_snapshot.droppedResults = m_droppedResults;
        m_snapshot.droppedEvents = m_droppedEvents;
        changes(m_snapshot);
        snapshot = m_snapshot;
    }
    notifySnapshot(snapshot);
}

QList<AutotestListener *> AutotestRuntime::listenersSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_listeners;
}

void AutotestRuntime::notifySnapshot(const RunSnapshot &snapshot)
{
    for (AutotestListener *listener : listenersSnapshot()) {
        try {
            listener->onSnapshot(snapshot);
        } catch (...) {
        }
    }
}

void AutotestRuntime::notifyResult(const StepResult &result)
{
    for (AutotestListener *listener : listenersSnapshot()) {
        try {
            listener->onResult(result);
        } catch (...) {
        }
    }
}

void AutotestRuntime::notifyTranscript(const TranscriptEntry &entry)
{
    for (AutotestListener *listener : listenersSnapshot()) {
        try {
            listener->onTranscript(entry);
        } catch (...) {
        }
    }
}

qint64 AutotestRuntime::wallNowNs()
{
    return QDateTime::currentMSecsSinceEpoch() * 1000000LL;
}

qint64 AutotestRuntime::monotonicNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

qint64 AutotestRuntime::elapsedMs(qint64 startedNs)
{
    return std::max<qint64>(0, (monotonicNowNs() - startedNs) / 1000000LL);
}

} // namespace egt::autotest
