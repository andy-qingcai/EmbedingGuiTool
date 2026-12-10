#include "tools/ppk2/application/service.h"

#include "tools/ppk2/application/messages.h"
#include "tools/ppk2/application/stats.h"

#include <QDebug>

#include <algorithm>
#include <stdexcept>

namespace egt::ppk2::application {

namespace {

QString exceptionText(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

} // namespace

Ppk2Service::Ppk2Service(std::unique_ptr<ProbeGateway> gateway,
                         std::unique_ptr<CaptureRepository> captureRepository, Clock *clock,
                         double statsIntervalS, double readTimeoutS, int readChunkBytes)
    : m_gateway(std::move(gateway))
    , m_captureRepository(std::move(captureRepository))
    , m_clock(clock)
{
    m_hasCaptureRepository = m_captureRepository != nullptr;
    if (!m_clock) {
        m_ownedClock = std::make_unique<SystemClock>();
        m_clock = m_ownedClock.get();
    }

    RunnerHooks hooks;
    hooks.onOpenOk = [this] { onOpenOk(); };
    hooks.onOpenFailed = [this](QString kind, QString message) {
        onOpenFailed(kind, message);
    };
    hooks.onDeviceError = [this](QString kind, QString message) {
        onDeviceError(kind, message);
    };
    hooks.onSoftError = [this](QString kind, QString message) { onSoftError(kind, message); };
    hooks.onStarted = [this](QString captureId) { onStarted(captureId); };
    hooks.onStopped = [this](std::optional<QString> path) { onStopped(std::move(path)); };
    hooks.onSamples = [this](const SampleBatch &batch) { dispatchSamples(batch); };
    hooks.publishState = [this] { publishState(); };
    hooks.publishStats = [this] { publishStats(); };
    hooks.onPowerCommandSent = [this](bool on) { onPowerCommandSent(on); };
    hooks.onClosed = [this] { onClosed(); };

    m_runner = std::make_unique<ProbeRunner>(std::move(m_gateway),
                                             std::move(m_captureRepository), m_clock,
                                             std::move(hooks), statsIntervalS, readTimeoutS,
                                             readChunkBytes);
    m_runner->start();
}

Ppk2Service::~Ppk2Service()
{
    shutdown(3.0);
    m_runner.reset();
}

// ---- discovery and connection ------------------------------------------------

QList<ProbeInfo> Ppk2Service::listDevices()
{
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        requireRunning();
        if (m_state == ProbeState::Streaming || m_discovering) {
            throw domain::InvalidSessionState(messages::discoverWhileMeasuring());
        }
        m_discovering = true;
    }
    const auto exchange = m_runner->newDiscover();
    m_runner->enqueueDiscover(exchange);
    const bool answered = exchange->wait(kDiscoverTimeoutS);
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        m_discovering = false;
    }
    if (!answered) {
        throw GatewayError(GatewayErrorKind::Timeout, messages::discoverTimeout());
    }
    if (exchange->error.has_value()) {
        throw *exchange->error;
    }
    QList<ProbeInfo> devices;
    for (const QString &port : exchange->ports) {
        ProbeInfo info;
        info.device = port;
        devices.append(info);
    }
    return devices;
}

void Ppk2Service::connectPort(const QString &port)
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        requireRunning();
        if (m_state != ProbeState::Disconnected && m_state != ProbeState::Error) {
            throw domain::InvalidSessionState(messages::connectWrongState(probeStateName(m_state)));
        }
        m_state = ProbeState::Connecting;
        m_pendingPort = port;
        m_error.reset();
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
    m_runner->enqueueConnect(port);
}

void Ppk2Service::disconnectProbe()
{
    ProbeSnapshot snapshot;
    bool needsClose = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        if (m_shutDown) {
            return; // the worker is gone; nothing left to close
        }
        needsClose = m_state == ProbeState::Connecting || m_state == ProbeState::Connected
            || m_state == ProbeState::Streaming;
        forgetSessionLocked(false);
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
    if (needsClose) {
        m_runner->enqueueDisconnect();
    }
}

// ---- device configuration ------------------------------------------------------

void Ppk2Service::setMode(MeasurementMode mode)
{
    if (mode != MeasurementMode::Ampere && mode != MeasurementMode::Source) {
        throw std::invalid_argument("unknown measurement mode");
    }
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    requireRunning();
    requireConnected(QStringLiteral("设置测量模式"));
    m_mode = mode;
    m_runner->enqueueSetMode(mode);
}

void Ppk2Service::setSourceVoltage(int millivolts, bool confirmed)
{
    const domain::SourceVoltage voltage(millivolts);
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    requireRunning();
    requireConnected(QStringLiteral("设置输出电压"));
    if (m_dutPower && !confirmed) {
        throw domain::ConfirmationRequired(messages::sourceVoltageNeedsConfirmation(voltage.millivolts));
    }
    m_sourceMv = voltage.millivolts;
    m_vddMv = voltage.millivolts; // the regulator voltage IS the VDD in SOURCE mode
    m_runner->enqueueSetSourceVoltage(voltage);
}

void Ppk2Service::setDutPower(bool on, bool confirmed)
{
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    requireRunning();
    if (m_state != ProbeState::Connected && m_state != ProbeState::Streaming) {
        throw domain::InvalidSessionState(
            messages::configWrongState(QStringLiteral("切换 DUT 电源"), probeStateName(m_state)));
    }
    if (on && !confirmed) {
        throw domain::ConfirmationRequired(messages::dutPowerNeedsConfirmation());
    }
    m_dutPower = on;
    m_powerOffPending = !on;
    m_runner->enqueueSetDutPower(on);
}

void Ppk2Service::setResistorRange(std::optional<int> range)
{
    if (range.has_value() && (*range < 0 || *range > 4)) {
        throw std::invalid_argument(messages::resistorRangeInvalid(*range).toStdString());
    }
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    requireRunning();
    requireConnected(QStringLiteral("设置量程"));
    m_resistorRange = range;
    m_runner->enqueueSetResistorRange(range);
}

void Ppk2Service::setSpikeFiltering(bool on)
{
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    requireRunning();
    requireConnected(QStringLiteral("设置尖峰滤波"));
    m_spikeFiltering = on;
    m_runner->enqueueSetSpikeFiltering(on);
}

void Ppk2Service::setVdd(int millivolts)
{
    const int vddMv = domain::SourceVoltage(millivolts).millivolts;
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    requireRunning();
    if (m_state != ProbeState::Connected && m_state != ProbeState::Streaming) {
        throw domain::InvalidSessionState(messages::vddWrongState(probeStateName(m_state)));
    }
    m_vddMv = vddMv;
    m_runner->enqueueSetVdd(vddMv);
}

// ---- measurement ----------------------------------------------------------------

void Ppk2Service::startMeasurement()
{
    MeasurementMode mode = MeasurementMode::Ampere;
    int vddMv = 5000;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        requireRunning();
        if (m_state != ProbeState::Connected) {
            throw domain::InvalidSessionState(
                messages::configWrongState(QStringLiteral("开始测量"), probeStateName(m_state)));
        }
        if (!m_mode.has_value()) {
            throw domain::InvalidSessionState(messages::modeRequired());
        }
        if (*m_mode == MeasurementMode::Source && !m_sourceMv.has_value()) {
            throw domain::InvalidSessionState(messages::sourceVoltageRequired());
        }
        if (!m_hasCaptureRepository) {
            throw CaptureError(messages::captureUnavailable());
        }
        m_capturePath.reset(); // a new measurement owns the capture-path display
        mode = *m_mode;
        vddMv = m_vddMv;
    }
    m_runner->enqueueStart(mode, vddMv);
}

void Ppk2Service::stopMeasurement()
{
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    requireRunning();
    if (m_state != ProbeState::Streaming) {
        throw domain::InvalidSessionState(messages::stopWrongState());
    }
    m_runner->enqueueStop();
}

// ---- observation ----------------------------------------------------------------

ProbeSnapshot Ppk2Service::snapshot() const
{
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    return buildSnapshotLocked();
}

Unsubscribe Ppk2Service::subscribe(std::shared_ptr<ProbeListener> listener)
{
    if (!listener) {
        return [] {};
    }
    const auto registry = m_registry;
    {
        std::lock_guard<std::mutex> lock(registry->mutex);
        registry->listeners.push_back(listener);
    }
    return [registry, listener]() {
        std::lock_guard<std::mutex> lock(registry->mutex);
        auto &listeners = registry->listeners;
        listeners.erase(std::remove(listeners.begin(), listeners.end(), listener),
                        listeners.end());
    };
}

void Ppk2Service::shutdown(double timeoutS, double finalizeTimeoutS)
{
    bool firstCall = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        firstCall = !m_shutDown;
        m_shutDown = true;
    }
    if (firstCall) {
        m_runner->enqueueClose();
    }
    double budget = std::max(timeoutS, 0.0);
    const bool captureLive = m_runner->captureActive();
    if (captureLive) {
        budget += std::max(finalizeTimeoutS, 0.0);
    }
    if (!m_runner->join(budget)) {
        if (captureLive) {
            qWarning().noquote() << messages::shutdownCaptureUnfinished(budget);
        } else {
            qWarning().noquote() << messages::shutdownWorkerBusy(budget);
        }
    }
}

// ---- worker-thread hooks (outcome handling; the lock is taken here) -------------

void Ppk2Service::onOpenOk()
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        if (m_state != ProbeState::Connecting) {
            return; // stale event (e.g. disconnect won the race)
        }
        m_state = ProbeState::Connected;
        m_port = m_pendingPort;
        m_identity = m_runner->identity();
        m_error.reset();
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::onOpenFailed(const QString &kind, const QString &message)
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        if (m_state != ProbeState::Connecting) {
            return;
        }
        m_state = ProbeState::Error;
        m_port = m_pendingPort;
        m_error = ProbeErrorInfo{kind, message, m_clock->nowNs()};
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::onPowerCommandSent(bool)
{
    std::lock_guard<std::recursive_mutex> lock(m_lock);
    m_powerOffPending = false;
    m_dutPowerMayPersist = false;
}

void Ppk2Service::onDeviceError(const QString &kind, const QString &message)
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        const bool powerOffFailed = m_powerOffPending;
        m_powerOffPending = false;
        if (powerOffFailed || m_dutPower) {
            // Nothing confirms the DUT was powered off, and the probe keeps its
            // output across a lost connection.
            m_dutPowerMayPersist = true;
        }
        const QString text = powerOffFailed ? messages::powerOffUnconfirmed(message) : message;
        if (m_state == ProbeState::Connected || m_state == ProbeState::Streaming) {
            m_state = ProbeState::Error;
        } else if (m_state == ProbeState::Disconnected && powerOffFailed) {
            // The power-off queued ahead of the user's disconnect never reached
            // the probe. Reporting it is the whole point of offering it.
        } else {
            return; // already in ERROR or disconnected: the first failure counts
        }
        m_error = ProbeErrorInfo{kind, text, m_clock->nowNs()};
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::onSoftError(const QString &kind, const QString &message)
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        m_error = ProbeErrorInfo{kind, message, m_clock->nowNs()};
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::onStarted(const QString &captureId)
{
    Q_UNUSED(captureId);
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        if (m_state != ProbeState::Connected) {
            return;
        }
        m_state = ProbeState::Streaming;
        m_error.reset(); // a fresh measurement clears an old soft-error badge
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::onStopped(std::optional<QString> path)
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        if (m_state == ProbeState::Streaming) {
            m_state = ProbeState::Connected;
        }
        m_capturePath = std::move(path);
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::onClosed()
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        forgetSessionLocked(true);
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::publishState()
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        snapshot = buildSnapshotLocked();
    }
    dispatchSnapshot(snapshot);
}

void Ppk2Service::publishStats()
{
    ProbeSnapshot snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_lock);
        snapshot = buildSnapshotLocked();
    }
    dispatchStats(snapshot);
}

// ---- snapshot assembly -----------------------------------------------------------

ProbeSnapshot Ppk2Service::buildSnapshotLocked() const
{
    ++m_revision;
    ProbeSnapshot snapshot;
    snapshot.revision = m_revision;
    snapshot.state = m_state;
    snapshot.port = m_port;
    snapshot.identity = m_identity;
    snapshot.mode = m_mode;
    snapshot.sourceMv = m_sourceMv;
    snapshot.dutPower = m_dutPower;
    snapshot.resistorRange = m_resistorRange;
    snapshot.spikeFiltering = m_spikeFiltering;
    snapshot.vddMv = m_vddMv;
    snapshot.stats = m_runner->latestStats();
    snapshot.capturePath = m_capturePath;
    snapshot.captureActive = m_runner->captureActive();
    snapshot.captureId = m_runner->captureId();
    snapshot.error = m_error;
    snapshot.dutPowerMayPersist = m_dutPowerMayPersist;
    return snapshot;
}

// ---- guards ----------------------------------------------------------------------

void Ppk2Service::requireRunning() const
{
    if (m_shutDown) {
        throw std::runtime_error(messages::serviceClosed().toStdString());
    }
}

void Ppk2Service::requireConnected(const QString &action) const
{
    if (m_state != ProbeState::Connected) {
        throw domain::InvalidSessionState(messages::configWrongState(action, probeStateName(m_state)));
    }
}

void Ppk2Service::forgetSessionLocked(bool keepCapturePath)
{
    if (m_dutPower || m_powerOffPending) {
        m_dutPowerMayPersist = true;
    }
    m_state = ProbeState::Disconnected;
    m_port.reset();
    m_pendingPort.reset();
    m_identity.reset();
    m_mode.reset();
    m_sourceMv.reset();
    m_dutPower = false;
    m_resistorRange.reset();
    m_spikeFiltering = true;
    m_vddMv = 5000;
    if (!keepCapturePath) {
        m_capturePath.reset();
    }
}

// ---- listener fan-out (outside the lock; one bad listener never spreads) ---------

void Ppk2Service::dispatchSamples(const SampleBatch &batch)
{
    std::vector<std::shared_ptr<ProbeListener>> listeners;
    {
        std::lock_guard<std::mutex> lock(m_registry->mutex);
        listeners = m_registry->listeners;
    }
    for (const auto &listener : listeners) {
        try {
            listener->onSamples(batch);
        } catch (const std::exception &) {
            // one bad listener never spreads
        }
    }
}

void Ppk2Service::dispatchSnapshot(const ProbeSnapshot &snapshot)
{
    std::vector<std::shared_ptr<ProbeListener>> listeners;
    {
        std::lock_guard<std::mutex> lock(m_registry->mutex);
        listeners = m_registry->listeners;
    }
    for (const auto &listener : listeners) {
        try {
            listener->onSnapshot(snapshot);
        } catch (const std::exception &) {
            // one bad listener never spreads
        }
    }
}

void Ppk2Service::dispatchStats(const ProbeSnapshot &snapshot)
{
    std::vector<std::shared_ptr<ProbeListener>> listeners;
    {
        std::lock_guard<std::mutex> lock(m_registry->mutex);
        listeners = m_registry->listeners;
    }
    for (const auto &listener : listeners) {
        try {
            listener->onStats(snapshot);
        } catch (const std::exception &) {
            // one bad listener never spreads
        }
    }
}

} // namespace egt::ppk2::application
