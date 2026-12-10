#include "tools/autotest/application/Service.h"

#include "tools/autotest/application/Messages.h"
#include "tools/autotest/domain/Errors.h"
#include "tools/autotest/domain/Plan.h"

#include <QThread>

#include <chrono>
#include <utility>

namespace egt::autotest {
namespace {

QString exceptionText(const std::exception &error)
{
    return QString::fromStdString(error.what());
}

} // namespace

AutotestService::AutotestService(SerialAutomationPort *port, ReportFactory reportFactory)
    : m_port(port),
      m_runtime(std::make_unique<AutotestRuntime>(port, std::move(reportFactory)))
{
    if (m_port != nullptr) {
        m_port->subscribe(m_runtime.get());
    }
}

AutotestService::~AutotestService()
{
    shutdown();
}

QList<SourceChoice> AutotestService::listSessions()
{
    if (m_port == nullptr) {
        return {};
    }
    return m_port->sessions();
}

bool AutotestService::isEndpointBusy(const QString &endpoint)
{
    return m_port != nullptr && m_port->isEndpointBusy(endpoint);
}

QString AutotestService::openSerial(const QString &endpoint, int baudRate,
                                    const QString &label)
{
    requireIdle();
    releaseOwned();
    QString sessionId;
    try {
        if (m_port == nullptr) {
            throw SourceError(QStringLiteral("串口服务不可用"));
        }
        sessionId = m_port->open(endpoint, baudRate, label);
    } catch (const std::exception &failure) {
        throw RunError(messages::openFailed(endpoint, exceptionText(failure)));
    }
    if (sessionId.isEmpty()) {
        throw RunError(messages::openFailed(endpoint, QStringLiteral("没有会话 id")));
    }
    m_sourceId = sessionId;
    m_sourceLabel = label.isEmpty() ? endpoint : label;
    m_hasSource = true;
    m_owned = true;
    m_runtime->attach(sessionId, m_sourceLabel);
    return sessionId;
}

void AutotestService::attach(const QString &sessionId)
{
    requireIdle();
    requireAlive();
    const QList<SourceChoice> sessions = listSessions();
    const SourceChoice *found = nullptr;
    for (const SourceChoice &choice : sessions) {
        if (choice.sessionId == sessionId) {
            found = &choice;
            break;
        }
    }
    if (found == nullptr) {
        throw RunError(messages::noSource());
    }
    if (!found->isOpen) {
        throw RunError(messages::sourceNotOpen(found->label));
    }
    releaseOwned();
    m_sourceId = sessionId;
    m_sourceLabel = found->label;
    m_hasSource = true;
    m_owned = false;
    m_runtime->attach(sessionId, found->label);
}

void AutotestService::detach(bool force)
{
    requireAlive();
    if (force && isActive(m_runtime->snapshot().state)) {
        m_runtime->stop();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (isActive(m_runtime->snapshot().state)
               && std::chrono::steady_clock::now() < deadline) {
            QThread::msleep(10);
        }
    }
    if (!force) {
        requireIdle();
    }
    const bool owned = m_owned;
    const QString sessionId = m_sourceId;
    m_sourceId.clear();
    m_sourceLabel.clear();
    m_hasSource = false;
    m_owned = false;
    m_runtime->detach();
    if (owned && !sessionId.isEmpty()) {
        closeQuietly(sessionId);
    }
}

void AutotestService::releaseOwned()
{
    const bool owned = m_owned;
    const QString sessionId = m_sourceId;
    m_sourceId.clear();
    m_sourceLabel.clear();
    m_hasSource = false;
    m_owned = false;
    if (owned && !sessionId.isEmpty()) {
        closeQuietly(sessionId);
    }
}

void AutotestService::closeQuietly(const QString &sessionId)
{
    if (m_port == nullptr) {
        return;
    }
    try {
        m_port->close(sessionId);
    } catch (...) {
        // An already-gone session is fine.
    }
}

TestPlan AutotestService::loadPlan(const QString &text)
{
    return parsePlan(text);
}

void AutotestService::start(const QString &planText, int repeat, bool stopOnFail)
{
    requireAlive();
    if (repeat < 1 || repeat > MAX_REPEAT) {
        throw RunError(QStringLiteral("重复次数必须在 1..%1 之间").arg(MAX_REPEAT));
    }
    const TestPlan plan = parsePlan(planText);
    if (!m_hasSource || m_sourceId.isEmpty()) {
        throw RunError(messages::noSource());
    }
    if (isActive(m_runtime->snapshot().state)) {
        throw RunError(messages::alreadyRunning());
    }
    const QList<SourceChoice> sessions = listSessions();
    const SourceChoice *current = nullptr;
    for (const SourceChoice &choice : sessions) {
        if (choice.sessionId == m_sourceId) {
            current = &choice;
            break;
        }
    }
    if (current == nullptr || !current->isOpen) {
        throw RunError(messages::sourceNotOpen(
            m_sourceLabel.isEmpty() ? m_sourceId : m_sourceLabel));
    }
    m_runtime->start(plan, planText, repeat, stopOnFail);
}

void AutotestService::stop()
{
    m_runtime->stop();
}

RunSnapshot AutotestService::snapshot()
{
    RunSnapshot snapshot = m_runtime->snapshot();
    const std::optional<QString> sourceId =
        m_hasSource ? std::optional<QString>(m_sourceId) : std::nullopt;
    const std::optional<QString> sourceLabel =
        m_hasSource ? std::optional<QString>(m_sourceLabel) : std::nullopt;
    if (snapshot.sourceId != sourceId || snapshot.sourceLabel != sourceLabel) {
        // Attach/detach is queued; show the requested source immediately.
        snapshot.sourceId = sourceId;
        snapshot.sourceLabel = sourceLabel;
    }
    return snapshot;
}

QList<StepResult> AutotestService::results()
{
    return m_runtime->results();
}

Unsubscribe AutotestService::subscribe(AutotestListener *listener)
{
    return m_runtime->subscribe(listener);
}

void AutotestService::shutdown(double timeoutS)
{
    if (m_shutDown) {
        return;
    }
    m_shutDown = true;
    const bool owned = m_owned;
    const QString sessionId = m_sourceId;
    m_sourceId.clear();
    m_sourceLabel.clear();
    m_hasSource = false;
    m_owned = false;
    if (m_port != nullptr) {
        try {
            m_port->unsubscribe(m_runtime.get());
        } catch (...) {
            // Teardown must always finish.
        }
    }
    m_runtime->shutdown(timeoutS);
    if (owned && !sessionId.isEmpty()) {
        closeQuietly(sessionId);
    }
}

void AutotestService::requireAlive() const
{
    if (m_shutDown) {
        throw RunError(QStringLiteral("产测服务已停止"));
    }
}

void AutotestService::requireIdle()
{
    requireAlive();
    if (isActive(m_runtime->snapshot().state)) {
        throw RunError(messages::alreadyRunning());
    }
}

} // namespace egt::autotest
