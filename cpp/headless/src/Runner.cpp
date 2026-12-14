#include "headless/src/Runner.h"

#include "headless/src/Cli.h"
#include "tools/autotest/application/Service.h"
#include "tools/autotest/domain/Errors.h"
#include "tools/autotest/domain/Plan.h"
#include "tools/autotest/infrastructure/ReportWriter.h"
#include "tools/autotest/infrastructure/SerialSourceAdapter.h"
#include "tools/serial/application/SerialService.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <memory>
#include <new>
#include <optional>

namespace egt::headless {
namespace {

constexpr qint64 MAX_PLAN_BYTES = 8 * 1024 * 1024;
constexpr int SESSION_OPEN_TIMEOUT_MS = 10000;
constexpr int START_ACK_TIMEOUT_MS = 10000;
constexpr int STOP_TIMEOUT_MS = 3000;
constexpr int EVENT_SLICE_MS = 10;

QString exceptionText(const std::exception &error)
{
    return QString::fromStdString(error.what());
}

void pumpEvents()
{
    QCoreApplication::processEvents(QEventLoop::AllEvents, EVENT_SLICE_MS);
}

bool waitForOpenSession(egt::serial::SerialService *serial, const QString &sessionId,
                        int timeoutMs, QString *error)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        pumpEvents();
        const std::optional<egt::serial::SessionSnapshot> snapshot = serial->session(sessionId);
        if (!snapshot.has_value()) {
            *error = QStringLiteral("串口会话在打开过程中消失");
            return false;
        }
        switch (snapshot->state) {
        case egt::serial::SessionState::Open:
            return true;
        case egt::serial::SessionState::Error:
            *error = snapshot->error.isEmpty() ? QStringLiteral("打开端口失败") : snapshot->error;
            return false;
        case egt::serial::SessionState::Closing:
        case egt::serial::SessionState::Closed:
            *error = QStringLiteral("串口会话已关闭");
            return false;
        case egt::serial::SessionState::Opening:
            break;
        }
        QThread::msleep(5);
    }
    *error = QStringLiteral("打开 %1 超时（%2 ms）").arg(sessionId).arg(timeoutMs);
    return false;
}

/// Stops a run and waits (bounded) for the worker to leave the active states.
void stopBounded(autotest::AutotestService *service)
{
    service->stop();
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < STOP_TIMEOUT_MS) {
        pumpEvents();
        if (!autotest::isActive(service->snapshot().state)) {
            return;
        }
        QThread::msleep(5);
    }
}

RunResult setupFailure(const RunRequest &request, const QString &message, qint64 elapsedMs = 0)
{
    RunResult result;
    result.status = RunResult::Status::SetupError;
    result.error = message;
    result.planPath = request.planPath;
    result.source = request.endpoint;
    result.baudRate = request.baudRate;
    result.workspace = request.workspace;
    result.repeat = request.repeat;
    result.stopOnFail = request.stopOnFail;
    result.durationMs = elapsedMs;
    return result;
}

} // namespace

int RunResult::exitCode() const
{
    switch (status) {
    case Status::Passed:
        return 0;
    case Status::SetupError:
        return 2;
    case Status::Failed:
        break;
    }
    return 1;
}

bool readPlanFile(const QString &path, QString *text, QString *error)
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        *error = QStringLiteral("计划文件不存在：%1").arg(path);
        return false;
    }
    if (info.size() > MAX_PLAN_BYTES) {
        *error = QStringLiteral("计划文件超过 %1 MiB：%2")
                     .arg(MAX_PLAN_BYTES / (1024 * 1024))
                     .arg(path);
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("无法读取计划文件：%1（%2）").arg(path, file.errorString());
        return false;
    }
    const QByteArray bytes = file.readAll();
    if (bytes.size() > MAX_PLAN_BYTES) {
        *error = QStringLiteral("计划文件超过 %1 MiB：%2")
                     .arg(MAX_PLAN_BYTES / (1024 * 1024))
                     .arg(path);
        return false;
    }
    *text = QString::fromUtf8(bytes);
    return true;
}

RunResult executePlan(const RunRequest &request)
{
    QElapsedTimer totalTimer;
    totalTimer.start();

    RunResult setup = setupFailure(request, QString());
    if (request.endpoint.trimmed().isEmpty()) {
        setup.error = QStringLiteral("没有指定字节来源；请显式给出 --source 或 --port");
        return setup;
    }
    if (request.timeoutMs < kMinTimeoutMs || request.timeoutMs > kMaxTimeoutMs) {
        setup.error = QStringLiteral("整体超时必须在 %1..%2 ms 之间")
                          .arg(kMinTimeoutMs)
                          .arg(kMaxTimeoutMs);
        return setup;
    }

    // Validate first, before any port or worker is touched.
    autotest::TestPlan plan;
    try {
        plan = autotest::parsePlan(request.planText);
    } catch (const std::exception &failure) {
        setup.error = QStringLiteral("计划无效：%1").arg(exceptionText(failure));
        return setup;
    }
    setup.planName = plan.name;
    setup.totalSteps = autotest::countActions(plan.steps);

    const auto failSetup = [&setup, &totalTimer](const QString &message) {
        RunResult failure = setup;
        failure.status = RunResult::Status::SetupError;
        failure.error = message;
        failure.durationMs = totalTimer.elapsed();
        return failure;
    };

    const QString sessionsRoot = QDir(request.workspace).filePath(QStringLiteral("sessions"));
    if (!QDir().mkpath(sessionsRoot)) {
        return failSetup(QStringLiteral("无法创建报告目录：%1").arg(sessionsRoot));
    }

    egt::serial::SerialService serial(request.workspace);
    autotest::SerialSourceAdapter adapter(&serial);
    autotest::AutotestService service(
        &adapter, [sessionsRoot]() -> std::unique_ptr<autotest::ReportPort> {
            return std::make_unique<autotest::ReportWriter>(sessionsRoot);
        });

    const auto teardown = [&service, &adapter, &serial]() {
        try {
            service.shutdown();
        } catch (...) {
        }
        try {
            adapter.shutdown();
        } catch (...) {
        }
        serial.shutdown();
    };

    QString sessionId;
    try {
        sessionId = service.openSerial(request.endpoint, request.baudRate,
                                       QStringLiteral("headless"));
    } catch (const std::exception &failure) {
        teardown();
        return failSetup(QStringLiteral("打开来源失败：%1").arg(exceptionText(failure)));
    }
    if (sessionId.isEmpty()) {
        teardown();
        return failSetup(QStringLiteral("打开来源失败：没有会话 id"));
    }

    QString openError;
    if (!waitForOpenSession(&serial, sessionId, SESSION_OPEN_TIMEOUT_MS, &openError)) {
        teardown();
        return failSetup(QStringLiteral("打开来源失败：%1").arg(openError));
    }

    try {
        service.start(request.planText, request.repeat, request.stopOnFail);
    } catch (const std::exception &failure) {
        teardown();
        return failSetup(QStringLiteral("无法开始运行：%1").arg(exceptionText(failure)));
    }

    bool timedOut = false;
    QString runError;
    QElapsedTimer runTimer;
    runTimer.start();

    // `start` only queues the command; wait until the worker acknowledges it
    // (Running) or has already finished. Without this, an idle snapshot right
    // after the call would look like "run over" and the CLI would tear down a
    // run that is about to begin.
    bool started = false;
    for (;;) {
        pumpEvents();
        const autotest::RunState state = service.snapshot().state;
        if (autotest::isActive(state)) {
            started = true;
            break;
        }
        if (state == autotest::RunState::Finished || state == autotest::RunState::Stopped
            || state == autotest::RunState::Error) {
            break;
        }
        if (runTimer.elapsed() >= START_ACK_TIMEOUT_MS) {
            runError = QStringLiteral("运行未在 %1 ms 内启动").arg(START_ACK_TIMEOUT_MS);
            break;
        }
        QThread::msleep(2);
    }
    while (started) {
        pumpEvents();
        if (!autotest::isActive(service.snapshot().state)) {
            break;
        }
        if (runTimer.elapsed() >= request.timeoutMs) {
            timedOut = true;
            break;
        }
        QThread::msleep(5);
    }
    if (timedOut) {
        stopBounded(&service);
    }

    RunResult result;
    result.planPath = request.planPath;
    result.planName = plan.name;
    result.totalSteps = autotest::countActions(plan.steps);
    result.repeat = request.repeat;
    result.stopOnFail = request.stopOnFail;
    result.source = request.endpoint;
    result.baudRate = request.baudRate;
    result.workspace = request.workspace;
    result.snapshot = service.snapshot();
    result.results = service.results();
    result.reportDir = result.snapshot.reportDir.value_or(QString());
    result.timedOut = timedOut;
    result.durationMs = runTimer.elapsed();
    if (timedOut) {
        result.error = QStringLiteral("整体运行超过 %1 ms，已请求停止").arg(request.timeoutMs);
    } else if (!runError.isEmpty()) {
        result.error = runError;
    } else if (result.snapshot.error.has_value()) {
        result.error = *result.snapshot.error;
    }

    const bool allPassed = !timedOut && runError.isEmpty()
        && result.snapshot.state == autotest::RunState::Finished
        && result.snapshot.failed == 0 && result.snapshot.skipped == 0;
    result.status = allPassed ? RunResult::Status::Passed : RunResult::Status::Failed;

    teardown();
    result.durationMs = runTimer.elapsed();
    return result;
}

} // namespace egt::headless
