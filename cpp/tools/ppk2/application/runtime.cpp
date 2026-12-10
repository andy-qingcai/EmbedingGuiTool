#include "tools/ppk2/application/runtime.h"

#include "tools/ppk2/application/messages.h"
#include "tools/ppk2/application/pipeline.h"
#include "tools/ppk2/application/stats.h"

#include <QDateTime>
#include <QDebug>
#include <QRandomGenerator>

#include <algorithm>
#include <cmath>

namespace egt::ppk2::application {

namespace {

QString exceptionText(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

QString newCaptureId()
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    const quint32 random = QRandomGenerator::global()->generate() & 0xFFFFFFu;
    return QStringLiteral("cap_%1_%2").arg(stamp).arg(random, 6, 16, QLatin1Char('0'));
}

} // namespace

ProbeRunner::ProbeRunner(std::unique_ptr<ProbeGateway> gateway,
                         std::unique_ptr<CaptureRepository> captureRepository, Clock *clock,
                         RunnerHooks hooks, double statsIntervalS, double readTimeoutS,
                         int readChunkBytes)
    : m_gateway(std::move(gateway))
    , m_captureRepository(std::move(captureRepository))
    , m_clock(clock)
    , m_hooks(std::move(hooks))
    , m_statsIntervalNs(static_cast<qint64>(statsIntervalS * 1'000'000'000.0))
    , m_readTimeoutS(readTimeoutS)
    , m_readChunkBytes(readChunkBytes)
{
    m_lastStatsMonoNs = m_clock->monotonicNs();
}

ProbeRunner::~ProbeRunner()
{
    if (m_threadStarted && m_thread.joinable()) {
        enqueueClose();
        m_thread.join();
    }
}

void ProbeRunner::start()
{
    if (m_threadStarted) {
        return;
    }
    m_threadStarted = true;
    m_thread = std::thread(&ProbeRunner::run, this);
}

bool ProbeRunner::join(double timeoutS)
{
    if (!m_threadStarted) {
        return true;
    }
    {
        std::unique_lock<std::mutex> lock(m_exitMutex);
        if (!m_exited) {
            m_exitCv.wait_for(lock, std::chrono::duration<double>(std::max(0.0, timeoutS)),
                              [this] { return m_exited; });
        }
        if (!m_exited) {
            return false;
        }
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    return true;
}

std::optional<DeviceIdentity> ProbeRunner::identity() const
{
    std::lock_guard<std::mutex> lock(m_mirrorMutex);
    return m_identity;
}

PowerStats ProbeRunner::latestStats() const
{
    std::lock_guard<std::mutex> lock(m_mirrorMutex);
    return m_latestStats;
}

bool ProbeRunner::captureActive() const
{
    std::lock_guard<std::mutex> lock(m_mirrorMutex);
    return m_captureActive;
}

std::optional<QString> ProbeRunner::captureId() const
{
    std::lock_guard<std::mutex> lock(m_mirrorMutex);
    return m_captureId;
}

// -- command queue ------------------------------------------------------------

void ProbeRunner::enqueueConnect(const QString &port)
{
    Command command;
    command.type = CommandType::Connect;
    command.port = port;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueDisconnect()
{
    Command command;
    command.type = CommandType::Disconnect;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueSetMode(MeasurementMode mode)
{
    Command command;
    command.type = CommandType::SetMode;
    command.mode = mode;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueSetSourceVoltage(domain::SourceVoltage voltage)
{
    Command command;
    command.type = CommandType::SetSourceVoltage;
    command.value = voltage.millivolts;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueSetDutPower(bool on)
{
    Command command;
    command.type = CommandType::SetDutPower;
    command.on = on;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueSetResistorRange(std::optional<int> range)
{
    Command command;
    command.type = CommandType::SetResistorRange;
    command.range = range;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueSetSpikeFiltering(bool on)
{
    Command command;
    command.type = CommandType::SetSpikeFiltering;
    command.on = on;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueSetVdd(int vddMv)
{
    Command command;
    command.type = CommandType::SetVdd;
    command.value = vddMv;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueStart(MeasurementMode mode, int vddMv)
{
    Command command;
    command.type = CommandType::Start;
    command.mode = mode;
    command.value = vddMv;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueStop()
{
    Command command;
    command.type = CommandType::Stop;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

std::shared_ptr<DiscoverExchange> ProbeRunner::newDiscover()
{
    return std::make_shared<DiscoverExchange>();
}

void ProbeRunner::enqueueDiscover(std::shared_ptr<DiscoverExchange> exchange)
{
    Command command;
    command.type = CommandType::Discover;
    command.discover = std::move(exchange);
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

void ProbeRunner::enqueueClose()
{
    Command command;
    command.type = CommandType::Close;
    {
        std::lock_guard<std::mutex> lock(m_commandMutex);
        m_commands.push_back(std::move(command));
    }
    m_commandCv.notify_one();
}

// -- worker thread -------------------------------------------------------------

void ProbeRunner::run()
{
    for (;;) {
        bool exit = false;
        try {
            exit = step();
        } catch (const std::exception &) {
            parkAfterBug();
        } catch (...) {
            parkAfterBug();
        }
        if (exit) {
            break;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_exitMutex);
        m_exited = true;
    }
    m_exitCv.notify_all();
}

bool ProbeRunner::step()
{
    if (m_parked || !m_measuring) {
        return commandStep(true);
    }
    if (commandStep(false)) {
        return true;
    }
    measureStep();
    return false;
}

bool ProbeRunner::commandStep(bool block)
{
    for (;;) {
        std::optional<Command> command;
        {
            std::unique_lock<std::mutex> lock(m_commandMutex);
            if (block) {
                m_commandCv.wait(lock, [this] { return !m_commands.empty(); });
                block = false;
            }
            if (m_commands.empty()) {
                return false;
            }
            command = std::move(m_commands.front());
            m_commands.pop_front();
        }
        if (command->type == CommandType::Close) {
            closeFlow();
            return true;
        }
        try {
            handleCommand(*command);
        } catch (const std::exception &error) {
            m_hooks.onSoftError(QStringLiteral("internal"),
                                messages::internalError(exceptionText(error)));
        } catch (...) {
            m_hooks.onSoftError(QStringLiteral("internal"),
                                messages::internalError(QStringLiteral("未知异常")));
        }
    }
}

void ProbeRunner::handleCommand(const Command &command)
{
    switch (command.type) {
    case CommandType::Connect:
        connectCommand(command);
        break;
    case CommandType::Disconnect:
        disconnectCommand();
        break;
    case CommandType::SetMode:
        if (gatewayOp(QStringLiteral("设置模式"),
                      [this, command] { m_gateway->setMode(command.mode); })) {
            m_hooks.publishState();
        }
        break;
    case CommandType::SetSourceVoltage:
        if (gatewayOp(QStringLiteral("设置输出电压"), [this, command] {
                m_gateway->setSourceVoltage(domain::SourceVoltage(command.value));
            })) {
            m_vddMv = command.value;
            m_hooks.publishState();
        }
        break;
    case CommandType::SetDutPower:
        if (gatewayOp(QStringLiteral("切换 DUT 电源"),
                      [this, command] { m_gateway->setDutPower(command.on); })) {
            m_hooks.onPowerCommandSent(command.on);
            m_hooks.publishState();
        }
        break;
    case CommandType::SetResistorRange:
        if (gatewayOp(QStringLiteral("设置量程"),
                      [this, command] { m_gateway->setResistorRange(command.range); })) {
            m_hooks.publishState();
        }
        break;
    case CommandType::SetSpikeFiltering:
        if (gatewayOp(QStringLiteral("设置尖峰滤波"),
                      [this, command] { m_gateway->setSpikeFiltering(command.on); })) {
            m_hooks.publishState();
        }
        break;
    case CommandType::SetVdd:
        m_vddMv = command.value;
        if (m_pipeline) {
            m_pipeline->setVddMv(command.value);
        }
        if (m_stats) {
            m_stats->setVddMv(command.value);
        }
        m_hooks.publishState();
        break;
    case CommandType::Start:
        startCommand(command);
        break;
    case CommandType::Stop:
        stopMeasurement(true);
        break;
    case CommandType::Discover:
        discoverCommand(command.discover);
        break;
    case CommandType::Close:
        closeFlow();
        break;
    }
}

void ProbeRunner::closeFlow()
{
    if (m_measuring) {
        try {
            stopMeasurement(true);
        } catch (const std::exception &) {
            m_measuring = false;
            abortCaptureQuietly();
            m_pipeline.reset();
            m_stats.reset();
            {
                std::lock_guard<std::mutex> lock(m_mirrorMutex);
                m_captureId.reset();
            }
        } catch (...) {
            m_measuring = false;
            abortCaptureQuietly();
            m_pipeline.reset();
            m_stats.reset();
            std::lock_guard<std::mutex> lock(m_mirrorMutex);
            m_captureId.reset();
        }
    }
    closeGatewayQuietly();
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_identity.reset();
    }
    try {
        m_hooks.onClosed();
    } catch (const std::exception &) {
        // on_closed is the last hook; a listener failure must not stop the exit
    }
}

void ProbeRunner::connectCommand(const Command &command)
{
    try {
        m_gateway->open(command.port);
    } catch (const GatewayError &error) {
        m_hooks.onOpenFailed(gatewayErrorKindName(error.kind()),
                             messages::openFailed(command.port, error.message()));
        return;
    } catch (const std::exception &error) {
        m_hooks.onOpenFailed(
            gatewayErrorKindName(GatewayErrorKind::OpenFailed),
            messages::openFailed(command.port, messages::internalError(exceptionText(error))));
        return;
    }
    const auto identity = m_gateway->identity();
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_identity = identity;
    }
    m_hooks.onOpenOk();
}

void ProbeRunner::disconnectCommand()
{
    if (m_measuring) {
        stopMeasurement(true);
    }
    closeGatewayQuietly();
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_identity.reset();
    }
    m_hooks.publishState();
}

void ProbeRunner::startCommand(const Command &command)
{
    m_vddMv = command.value;
    domain::CalibrationTable calibration;
    try {
        calibration = m_gateway->calibration();
    } catch (const GatewayError &error) {
        deviceFailed(QStringLiteral("读取校准参数"), error);
        return;
    } catch (const std::exception &error) {
        deviceError(QStringLiteral("internal"),
                    messages::internalError(exceptionText(error)));
        return;
    }

    auto pipeline = std::make_unique<SamplePipeline>(calibration, command.value);
    auto stats = std::make_unique<RunningStats>(m_clock, command.value);

    domain::CaptureMeta meta;
    meta.captureId = newCaptureId();
    meta.mode = modeName(command.mode);
    meta.vddMv = command.value;
    meta.sampleRate = 0.0;
    meta.nSamples = 0;
    meta.startedAt = static_cast<double>(m_clock->nowNs()) / 1e9;
    meta.durationS = 0.0;
    meta.missedSamples = 0;
    const auto openedIdentity = this->identity();
    meta.calibrated = openedIdentity.has_value() ? openedIdentity->calibrated : false;
    meta.hwCode = openedIdentity.has_value() ? openedIdentity->hwCode : std::nullopt;

    if (!m_captureRepository) {
        m_hooks.onSoftError(QStringLiteral("capture_failed"),
                            messages::captureStartFailed(QStringLiteral("未配置存储后端")));
        return;
    }
    std::unique_ptr<CaptureWriter> writer;
    try {
        writer = m_captureRepository->start(meta);
    } catch (const std::exception &error) {
        m_hooks.onSoftError(QStringLiteral("capture_failed"),
                            messages::captureStartFailed(exceptionText(error)));
        return;
    }
    try {
        m_gateway->startStream();
    } catch (const GatewayError &error) {
        abortWriterQuietly(writer.get());
        deviceFailed(QStringLiteral("启动测量"), error);
        return;
    } catch (const std::exception &error) {
        abortWriterQuietly(writer.get());
        deviceFailed(QStringLiteral("启动测量"),
                     GatewayError(GatewayErrorKind::Io, exceptionText(error)));
        return;
    }

    m_pipeline = std::move(pipeline);
    m_stats = std::move(stats);
    m_writer = std::move(writer);
    m_captureMeta = meta;
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_captureActive = true;
        m_captureId = meta.captureId;
        m_latestStats = PowerStats();
    }
    m_measuring = true;
    m_lastStatsMonoNs = m_clock->monotonicNs();
    m_dataSinceStats = false;
    m_hooks.onStarted(meta.captureId);
}

void ProbeRunner::measureStep()
{
    QByteArray data;
    try {
        data = m_gateway->readStream(m_readChunkBytes, m_readTimeoutS);
    } catch (const GatewayError &error) {
        if (error.kind() == GatewayErrorKind::DeviceLost) {
            deviceError(gatewayErrorKindName(error.kind()), messages::deviceLost(error.message()));
        } else {
            deviceError(gatewayErrorKindName(error.kind()), messages::readFailed(error.message()));
        }
        return;
    } catch (const std::exception &error) {
        deviceError(gatewayErrorKindName(GatewayErrorKind::Io),
                    messages::readFailed(messages::internalError(exceptionText(error))));
        return;
    }
    if (!data.isEmpty()) {
        ingest(data);
    }
    statsStep();
}

void ProbeRunner::ingest(const QByteArray &data)
{
    if (!m_pipeline || !m_stats) {
        return;
    }
    SampleBatch batch = m_pipeline->feed(data, m_clock->nowNs());
    if (batch.isEmpty()) {
        return; // only a partial word so far
    }
    m_stats->add(batch);
    const PowerStats stats = m_stats->snapshot();
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_latestStats = stats;
    }
    m_dataSinceStats = true;
    if (m_writer) {
        try {
            m_writer->append(batch);
        } catch (const std::exception &error) {
            captureSoftFailed(m_writer.get(), exceptionText(error));
        } catch (...) {
            captureSoftFailed(m_writer.get(), QStringLiteral("未知异常"));
        }
    }
    m_hooks.onSamples(batch);
}

void ProbeRunner::statsStep()
{
    if (!m_dataSinceStats) {
        return;
    }
    const qint64 nowMono = m_clock->monotonicNs();
    if (nowMono - m_lastStatsMonoNs < m_statsIntervalNs) {
        return;
    }
    m_lastStatsMonoNs = nowMono;
    m_dataSinceStats = false;
    m_hooks.publishStats();
}

void ProbeRunner::stopMeasurement(bool finalize)
{
    if (!m_measuring) {
        m_hooks.publishState();
        return;
    }
    m_measuring = false;
    std::optional<std::pair<QString, QString>> deviceFailure;
    try {
        m_gateway->stopStream();
    } catch (const GatewayError &error) {
        deviceFailure = std::make_pair(gatewayErrorKindName(error.kind()),
                                       messages::commandFailed(QStringLiteral("停止测量"),
                                                               error.message()));
    } catch (const std::exception &error) {
        deviceFailure = std::make_pair(
            gatewayErrorKindName(GatewayErrorKind::Io),
            messages::commandFailed(QStringLiteral("停止测量"),
                                    messages::internalError(exceptionText(error))));
    }
    if (!deviceFailure.has_value()) {
        // One bounded read flushes the parser's tail; leftovers < 4 bytes (a torn
        // final word) are dropped by design.
        try {
            const QByteArray residual = m_gateway->readStream(m_readChunkBytes,
                                                              kStopDrainTimeoutS);
            if (!residual.isEmpty()) {
                try {
                    ingest(residual);
                } catch (const std::exception &) {
                    // ingesting the residual is best effort; the stop still lands
                }
            }
        } catch (const GatewayError &error) {
            deviceFailure = std::make_pair(gatewayErrorKindName(error.kind()),
                                           messages::readFailed(error.message()));
        } catch (const std::exception &error) {
            deviceFailure = std::make_pair(
                gatewayErrorKindName(GatewayErrorKind::Io),
                messages::readFailed(messages::internalError(exceptionText(error))));
        }
    }
    std::optional<QString> path;
    if (finalize) {
        path = finalizeCapture();
    } else {
        abortCaptureQuietly();
    }
    m_writer.reset();
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_captureActive = false;
        m_captureId.reset();
    }
    m_pipeline.reset();
    m_stats.reset();
    if (deviceFailure.has_value()) {
        closeGatewayQuietly();
        m_hooks.onDeviceError(deviceFailure->first, deviceFailure->second);
    } else {
        m_hooks.onStopped(path);
    }
}

std::optional<QString> ProbeRunner::finalizeCapture()
{
    if (!m_writer) {
        return std::nullopt;
    }
    const PowerStats stats = m_stats ? m_stats->snapshot() : PowerStats();
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_latestStats = stats;
    }
    QVariantMap fields;
    fields.insert(QStringLiteral("sample_rate"),
                  std::round(stats.measuredRateHz * 10.0) / 10.0);
    fields.insert(QStringLiteral("missed_samples"), stats.missedSamples);
    fields.insert(QStringLiteral("mode"),
                  m_captureMeta.has_value() ? m_captureMeta->mode : QStringLiteral("?"));
    fields.insert(QStringLiteral("vdd_mv"), m_vddMv);
    const auto identityNow = this->identity();
    fields.insert(QStringLiteral("calibrated"),
                  identityNow.has_value() ? identityNow->calibrated : false);
    if (identityNow.has_value() && identityNow->hwCode.has_value()) {
        fields.insert(QStringLiteral("hw_code"), *identityNow->hwCode);
    }
    try {
        m_writer->updateMeta(fields);
    } catch (const std::exception &error) {
        // Finalising anyway would write an npz whose sample_rate and
        // missed_samples are still the placeholders. The spool stays.
        abortWriterQuietly(m_writer.get());
        m_writer.reset();
        qWarning("ppk2: capture update_meta failed: %s", qUtf8Printable(exceptionText(error)));
        recordCaptureError(
            messages::captureFailed(messages::internalError(QStringLiteral("写入采集元数据失败"))));
        return std::nullopt;
    }
    try {
        return m_writer->finalize();
    } catch (const std::exception &error) {
        recordCaptureError(messages::captureFailed(exceptionText(error)));
    }
    return std::nullopt;
}

void ProbeRunner::captureSoftFailed(CaptureWriter *writer, const QString &reason)
{
    if (m_writer.get() == writer) {
        std::unique_ptr<CaptureWriter> owned = std::move(m_writer);
        {
            std::lock_guard<std::mutex> lock(m_mirrorMutex);
            m_captureActive = false;
        }
        if (owned) {
            try {
                owned->abort();
            } catch (const std::exception &) {
                // best effort: the measurement continues either way
            }
        }
    }
    m_hooks.onSoftError(QStringLiteral("capture_failed"), messages::captureFailed(reason));
}

void ProbeRunner::recordCaptureError(const QString &message)
{
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_captureActive = false;
    }
    m_hooks.onSoftError(QStringLiteral("capture_failed"), message);
}

void ProbeRunner::abortCaptureQuietly()
{
    std::unique_ptr<CaptureWriter> owned = std::move(m_writer);
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_captureActive = false;
    }
    if (owned) {
        abortWriterQuietly(owned.get());
    }
}

void ProbeRunner::abortWriterQuietly(CaptureWriter *writer)
{
    if (!writer) {
        return;
    }
    try {
        writer->abort();
    } catch (const std::exception &) {
        // the caller is on a failure path already
    }
}

bool ProbeRunner::gatewayOp(const QString &action, const std::function<void()> &call)
{
    try {
        call();
    } catch (const GatewayError &error) {
        deviceFailed(action, error);
        return false;
    } catch (const std::exception &error) {
        m_hooks.onDeviceError(
            gatewayErrorKindName(GatewayErrorKind::Io),
            messages::commandFailed(action, messages::internalError(exceptionText(error))));
        closeGatewayQuietly();
        return false;
    }
    return true;
}

void ProbeRunner::deviceFailed(const QString &action, const GatewayError &error)
{
    deviceError(gatewayErrorKindName(error.kind()),
                messages::commandFailed(action, error.message()));
}

void ProbeRunner::deviceError(const QString &kind, const QString &message)
{
    m_measuring = false;
    abortCaptureQuietly();
    m_pipeline.reset();
    m_stats.reset();
    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_captureId.reset();
    }
    closeGatewayQuietly();
    m_hooks.onDeviceError(kind, message);
}

void ProbeRunner::closeGatewayQuietly()
{
    try {
        m_gateway->close();
    } catch (const std::exception &) {
        // closing is the last act; an adapter failure cannot stop it
    }
}

void ProbeRunner::discoverCommand(const std::shared_ptr<DiscoverExchange> &exchange)
{
    if (!exchange) {
        return;
    }
    try {
        exchange->complete(m_gateway->discover(), std::nullopt);
    } catch (const GatewayError &error) {
        exchange->complete({}, error);
    } catch (const std::exception &error) {
        exchange->complete(
            {}, GatewayError(GatewayErrorKind::Io,
                             messages::discoverFailed(exceptionText(error))));
    }
}

void ProbeRunner::parkAfterBug()
{
    m_parked = true;
    try {
        deviceError(QStringLiteral("internal"),
                    messages::internalError(QStringLiteral("工作线程异常，已停止读取")));
    } catch (const std::exception &) {
        // parked anyway: the command loop keeps serving
    }
}

} // namespace egt::ppk2::application
