#include "tools/imu/application/Worker.h"

#include "tools/imu/domain/Messages.h"

#include <QMetaType>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace egt::imu::application {
namespace {

using Clock = std::chrono::steady_clock;

QString actionText(CommandAction action)
{
    switch (action) {
    case CommandAction::StartStream:
        return QStringLiteral("开始数据流");
    case CommandAction::StopStream:
        return QStringLiteral("停止数据流");
    case CommandAction::SaveParams:
        return QStringLiteral("保存参数");
    case CommandAction::GyroCal:
        return QStringLiteral("陀螺校准");
    case CommandAction::AccelCal:
        return QStringLiteral("加速度计校准");
    case CommandAction::SoftReset:
        return QStringLiteral("软复位");
    case CommandAction::ClearErrors:
        return QStringLiteral("清除错误");
    case CommandAction::Recenter:
        return QStringLiteral("回中");
    }
    return QStringLiteral("命令");
}

QString ackResultText(int result)
{
    switch (result) {
    case 0:
        return QStringLiteral("OK");
    case 1:
        return QStringLiteral("ERROR");
    case 2:
        return QStringLiteral("BUSY");
    case 3:
        return QStringLiteral("BAD_PARAM");
    case 4:
        return QStringLiteral("TIMEOUT");
    default:
        return QStringLiteral("未知(%1)").arg(result);
    }
}

} // namespace

ImuWorker::ImuWorker(Hooks hooks, int ackTimeoutMs, int maxRetries, int publishIntervalMs)
    : m_hooks(std::move(hooks)),
      m_ackTimeoutMs(std::max(1, ackTimeoutMs)),
      m_maxRetries(std::max(0, maxRetries)),
      m_publishIntervalMs(std::max(1, publishIntervalMs))
{
    if (!m_hooks.onSnapshot) {
        m_hooks.onSnapshot = [](const ImuSnapshot &) {};
    }
    if (!m_hooks.onOutcome) {
        m_hooks.onOutcome = [](const CommandOutcome &) {};
    }
    if (!m_hooks.onLog) {
        m_hooks.onLog = [](const QString &) {};
    }
    qRegisterMetaType<ImuSnapshot>("egt::imu::application::ImuSnapshot");
    qRegisterMetaType<CommandOutcome>("egt::imu::application::CommandOutcome");
    m_lastSampleAt = Clock::now();
    m_lastPublish = Clock::now();
}

ImuWorker::~ImuWorker()
{
    requestStop();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void ImuWorker::start()
{
    if (m_started) {
        return;
    }
    m_started = true;
    m_thread = std::thread(&ImuWorker::run, this);
}

bool ImuWorker::stop(double timeoutS)
{
    if (!m_started) {
        return true;
    }
    requestStop();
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

void ImuWorker::requestStop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopRequested = true;
    }
    m_cv.notify_all();
}

void ImuWorker::ingest(const QByteArray &bytes)
{
    if (bytes.isEmpty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        while (!m_bytes.empty()
               && (static_cast<int>(m_bytes.size()) >= kMaxQueuedChunks
                   || m_queuedBytes + bytes.size() > kMaxQueuedBytes)) {
            m_droppedBytes += static_cast<quint64>(m_bytes.front().size());
            m_queuedBytes -= m_bytes.front().size();
            m_bytes.pop_front();
        }
        if (bytes.size() > kMaxQueuedBytes) {
            m_droppedBytes += static_cast<quint64>(bytes.size());
            m_cv.notify_one();
            return;
        }
        m_bytes.push_back(bytes);
        m_queuedBytes += bytes.size();
    }
    m_cv.notify_one();
}

void ImuWorker::enqueue(Command command)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        while (m_commands.size() >= 64) {
            m_commands.pop_front();
        }
        m_commands.push_back(std::move(command));
    }
    m_cv.notify_one();
}

void ImuWorker::setSource(bool open, const QString &label, bool simulator)
{
    Command command;
    command.kind = Command::Kind::SetSource;
    command.open = open;
    command.simulator = simulator;
    command.label = label;
    enqueue(std::move(command));
}

void ImuWorker::resetSession()
{
    Command command;
    command.kind = Command::Kind::Reset;
    enqueue(std::move(command));
}

bool ImuWorker::trackCommand(CommandAction action, quint8 cmdType, quint8 seq,
                             const QByteArray &frame)
{
    auto ack = std::make_shared<TrackAck>();
    Command command;
    command.kind = Command::Kind::Track;
    command.pending.action = action;
    command.pending.cmdType = cmdType;
    command.pending.seq = seq;
    command.pending.frame = frame;
    command.pending.retriesLeft = m_maxRetries;
    command.pending.deadline = Clock::now() + std::chrono::milliseconds(m_ackTimeoutMs);
    command.ack = ack;
    enqueue(std::move(command));

    std::unique_lock<std::mutex> lock(ack->mutex);
    return ack->cv.wait_for(lock, std::chrono::milliseconds(250),
                            [&ack] { return ack->done; });
}

void ImuWorker::cancelCommand(quint8 seq)
{
    Command command;
    command.kind = Command::Kind::Cancel;
    command.seq = seq;
    enqueue(std::move(command));
}

ImuSnapshot ImuWorker::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mirrorMutex);
    return m_mirror;
}

void ImuWorker::run()
{
    for (;;) {
        processCommands();
        processBytes();
        checkTimeouts();

        const auto now = Clock::now();
        const auto nextPublish = m_lastPublish + std::chrono::milliseconds(m_publishIntervalMs);
        if (now >= nextPublish) {
            publish();
        }

        bool done = false;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            done = m_stopRequested && m_bytes.empty() && m_commands.empty();
            if (!done) {
                const auto deadline = std::min(nextPublish + std::chrono::milliseconds(1),
                                               Clock::now() + std::chrono::milliseconds(100));
                m_cv.wait_until(lock, deadline, [this] {
                    return m_stopRequested || !m_bytes.empty() || !m_commands.empty();
                });
            }
        }
        if (done) {
            break;
        }
    }
    publish();
    {
        std::lock_guard<std::mutex> lock(m_exitMutex);
        m_exited = true;
    }
    m_exitCv.notify_all();
}

void ImuWorker::processCommands()
{
    std::deque<Command> commands;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        commands.swap(m_commands);
    }
    for (const Command &command : commands) {
        switch (command.kind) {
        case Command::Kind::Stop: {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopRequested = true;
            break;
        }
        case Command::Kind::SetSource:
            m_sourceOpen = command.open;
            m_sourceLabel = command.label;
            m_simulator = command.simulator;
            m_lastSampleAt = Clock::now();
            log(command.open ? QStringLiteral("数据源：%1").arg(command.label)
                             : QStringLiteral("数据源已断开"));
            break;
        case Command::Kind::Reset:
            resetState();
            break;
        case Command::Kind::Track:
            if (m_pending.size() >= 16) {
                m_pending.pop_front();
            }
            m_pending.push_back(command.pending);
            if (command.ack) {
                {
                    std::lock_guard<std::mutex> lock(command.ack->mutex);
                    command.ack->done = true;
                }
                command.ack->cv.notify_all();
            }
            break;
        case Command::Kind::Cancel:
            for (auto it = m_pending.begin(); it != m_pending.end();) {
                if (it->seq == command.seq) {
                    it = m_pending.erase(it);
                } else {
                    ++it;
                }
            }
            break;
        }
    }
}

void ImuWorker::processBytes()
{
    std::deque<QByteArray> chunks;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        chunks.swap(m_bytes);
        m_queuedBytes = 0;
    }
    for (const QByteArray &chunk : chunks) {
        const QList<domain::Frame> frames = m_parser.feed(chunk);
        if (!frames.isEmpty()) {
            processFrames(frames);
        }
    }
}

void ImuWorker::processFrames(const QList<domain::Frame> &frames)
{
    for (const domain::Frame &frame : frames) {
        handleFrame(frame);
    }
}

void ImuWorker::handleFrame(const domain::Frame &frame)
{
    switch (static_cast<domain::FrameType>(frame.type)) {
    case domain::FrameType::ImuData: {
        const auto sample = domain::decodeImuData(frame.payload);
        if (!sample.has_value()) {
            ++m_badFrames;
            return;
        }
        handleSample(*sample);
        break;
    }
    case domain::FrameType::Status: {
        const auto status = domain::decodeStatus(frame.payload);
        if (!status.has_value()) {
            ++m_badFrames;
            return;
        }
        handleStatus(*status);
        break;
    }
    case domain::FrameType::Ack: {
        const auto ack = domain::decodeAck(frame.payload);
        if (!ack.has_value()) {
            ++m_badFrames;
            return;
        }
        handleAck(*ack);
        break;
    }
    case domain::FrameType::CalResult: {
        const auto result = domain::decodeCalResult(frame.payload);
        if (!result.has_value()) {
            ++m_badFrames;
            return;
        }
        handleCalResult(*result);
        break;
    }
    case domain::FrameType::ParamValue: {
        const auto value = domain::decodeParamValue(frame.payload);
        if (!value.has_value()) {
            ++m_badFrames;
            return;
        }
        handleParam(*value);
        break;
    }
    case domain::FrameType::QuatData: {
        const auto quat = domain::decodeQuatData(frame.payload);
        if (!quat.has_value()) {
            ++m_badFrames;
            return;
        }
        if (!m_quatSeen) {
            m_quatSeen = true;
            log(QStringLiteral("收到 QUAT_DATA（预留帧，仅解码显示）：w=%1 x=%2 y=%3 z=%4，"
                               "flags=0x%5")
                    .arg(quat->component(0), 0, 'f', 4)
                    .arg(quat->component(1), 0, 'f', 4)
                    .arg(quat->component(2), 0, 'f', 4)
                    .arg(quat->component(3), 0, 'f', 4)
                    .arg(quat->flags, 4, 16, QLatin1Char('0')));
        }
        break;
    }
    case domain::FrameType::SetParam:
    case domain::FrameType::GetParam:
    case domain::FrameType::Command:
        // Host-to-device frames echoed by a device are not part of the monitor.
        break;
    }
}

void ImuWorker::handleSample(const domain::ImuSample &sample)
{
    const double gyro[3] = {sample.gyroDps(0), sample.gyroDps(1), sample.gyroDps(2)};
    const double accel[3] = {sample.accelG(0), sample.accelG(1), sample.accelG(2)};

    double dt = 0.0;
    if (m_hasLastSample) {
        const qint32 diffMs = static_cast<qint32>(sample.deviceTimeMs - m_lastDeviceTimeMs);
        if (diffMs > 0) {
            dt = diffMs / 1000.0;
        }
    }
    m_attitude.update(gyro, accel, std::clamp(dt, 0.001, 0.5));
    m_history.add(sample);
    m_lastDeviceTimeMs = sample.deviceTimeMs;
    m_hasLastSample = true;
    m_lastSampleAt = Clock::now();
}

void ImuWorker::handleStatus(const domain::Status &status)
{
    m_hasStatus = true;
    m_deviceState = status.state;
    m_errorFlags = status.errorFlags;
    m_fwVersion = status.fwVersion;
    m_hwId = status.hwId;
    m_deviceRateHz = status.rateHz;
    m_uptimeMs = status.uptimeMs;
    m_statusTempC = status.tempC();
}

void ImuWorker::handleAck(const domain::Ack &ack)
{
    auto match = std::find_if(m_pending.begin(), m_pending.end(), [&ack](const Pending &pending) {
        return pending.seq == static_cast<quint8>(ack.cmdSeq & 0xFF)
            && pending.cmdType == ack.cmdType;
    });
    if (match == m_pending.end()) {
        log(QStringLiteral("收到未匹配的 ACK：命令 0x%1 序号 %2 结果 %3")
                .arg(ack.cmdType, 2, 16, QLatin1Char('0'))
                .arg(ack.cmdSeq)
                .arg(ackResultText(ack.result)));
        return;
    }

    CommandOutcome outcome;
    outcome.action = match->action;
    outcome.cmdType = match->cmdType;
    outcome.seq = match->seq;
    outcome.ackResult = ack.result;
    if (ack.result == 0) {
        outcome.kind = OutcomeKind::AckOk;
        outcome.text = QStringLiteral("%1：ACK OK（序号 %2）")
                           .arg(actionText(match->action))
                           .arg(match->seq);
    } else {
        outcome.kind = OutcomeKind::AckRejected;
        outcome.text = QStringLiteral("%1：设备回复 %2（序号 %3）")
                           .arg(actionText(match->action))
                           .arg(ackResultText(ack.result))
                           .arg(match->seq);
    }
    m_pending.erase(match);
    emitOutcome(outcome);
}

void ImuWorker::handleCalResult(const domain::CalResult &result)
{
    CommandOutcome outcome;
    outcome.action = result.calType == 0 ? CommandAction::GyroCal : CommandAction::AccelCal;
    outcome.kind = OutcomeKind::CalResult;
    outcome.cmdType = static_cast<quint8>(domain::FrameType::CalResult);
    for (int i = 0; i < 3; ++i) {
        outcome.values[i] = result.values[i];
    }
    outcome.quality = result.quality;

    QString statusText;
    switch (result.status) {
    case 0:
        statusText = QStringLiteral("成功");
        break;
    case 1:
        statusText = QStringLiteral("失败（检测到运动）");
        break;
    case 2:
        statusText = QStringLiteral("超时");
        break;
    default:
        statusText = QStringLiteral("未知状态 %1").arg(result.status);
        break;
    }
    const QString unit = result.calType == 0 ? QStringLiteral("dps") : QStringLiteral("g");
    outcome.text = QStringLiteral("%1：%2，偏置 [%3, %4, %5] %6，质量 %7")
                       .arg(result.calType == 0 ? QStringLiteral("陀螺校准")
                                                : QStringLiteral("加速度计校准"))
                       .arg(statusText)
                       .arg(result.values[0], 0, 'f', 3)
                       .arg(result.values[1], 0, 'f', 3)
                       .arg(result.values[2], 0, 'f', 3)
                       .arg(unit)
                       .arg(result.quality, 0, 'f', 3);
    emitOutcome(outcome);
}

void ImuWorker::handleParam(const domain::ParamValue &value)
{
    if (value.type == 1) {
        log(QStringLiteral("参数 %1 = %2").arg(value.paramId).arg(value.floatValue, 0, 'f', 4));
    } else {
        log(QStringLiteral("参数 %1 = %2").arg(value.paramId).arg(value.intValue));
    }
}

void ImuWorker::checkTimeouts()
{
    const auto now = Clock::now();
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (now < it->deadline) {
            ++it;
            continue;
        }
        if (it->retriesLeft > 0) {
            --it->retriesLeft;
            it->deadline = now + std::chrono::milliseconds(m_ackTimeoutMs);
            const QByteArray frame = it->frame;
            const int remaining = it->retriesLeft;
            const CommandAction action = it->action;
            log(QStringLiteral("%1：等待 ACK 超时，重发（剩余重试 %2 次）")
                    .arg(actionText(action))
                    .arg(remaining));
            if (m_hooks.onResend) {
                m_hooks.onResend(frame);
            }
            ++it;
            continue;
        }

        CommandOutcome outcome;
        outcome.action = it->action;
        outcome.cmdType = it->cmdType;
        outcome.seq = it->seq;
        outcome.kind = OutcomeKind::Timeout;
        outcome.text = QStringLiteral("%1：等待 ACK 超时（序号 %2，已重试 %3 次）")
                           .arg(actionText(it->action))
                           .arg(it->seq)
                           .arg(m_maxRetries);
        it = m_pending.erase(it);
        emitOutcome(outcome);
    }
}

void ImuWorker::publish()
{
    int queuedBytes = 0;
    quint64 droppedBytes = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        queuedBytes = m_queuedBytes;
        droppedBytes = m_droppedBytes;
    }

    ImuSnapshot snapshot;
    snapshot.hasSource = m_sourceOpen;
    snapshot.simulator = m_simulator;
    snapshot.sourceLabel = m_sourceLabel;
    snapshot.hasSample = m_hasLastSample;
    snapshot.queuedBytes = queuedBytes;
    snapshot.droppedBytes = droppedBytes;
    snapshot.samples = m_history.totalSamples();
    snapshot.lostSamples = m_history.lostSamples();
    snapshot.gapEvents = m_history.gapEvents();
    snapshot.seqResets = m_history.seqResets();
    snapshot.rateHz = m_history.rateHz();
    snapshot.crcErrors = m_parser.crcErrors();
    snapshot.badFrames = m_badFrames;
    snapshot.lastOutcome = m_lastOutcomeText;
    snapshot.hasStatus = m_hasStatus;
    snapshot.deviceState = m_deviceState;
    snapshot.errorFlags = m_errorFlags;
    snapshot.fwVersion = m_fwVersion;
    snapshot.hwId = m_hwId;
    snapshot.deviceRateHz = m_deviceRateHz;
    snapshot.uptimeMs = m_uptimeMs;

    if (m_hasLastSample) {
        const domain::ImuSample &latest = m_history.latest();
        snapshot.lastSample = latest;
        for (int axis = 0; axis < 3; ++axis) {
            snapshot.gyroDps[axis] = latest.gyroDps(axis);
            snapshot.accelG[axis] = latest.accelG(axis);
        }
        snapshot.accelNormG = latest.accelNormG();
        snapshot.tempC = latest.tempC();
        snapshot.streamActive = Clock::now() - m_lastSampleAt < std::chrono::milliseconds(750);
        snapshot.window = m_history.recent(kChartWindow);
    } else if (m_hasStatus) {
        snapshot.tempC = m_statusTempC;
    }
    if (m_attitude.initialized()) {
        snapshot.attitudeDeg[0] = m_attitude.rollDeg();
        snapshot.attitudeDeg[1] = m_attitude.pitchDeg();
        snapshot.attitudeDeg[2] = m_attitude.yawDeg();
    }

    {
        std::lock_guard<std::mutex> lock(m_mirrorMutex);
        m_mirror = snapshot;
    }
    m_lastPublish = Clock::now();
    m_hooks.onSnapshot(snapshot);
}

void ImuWorker::resetState()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_droppedBytes += static_cast<quint64>(m_queuedBytes);
        m_queuedBytes = 0;
        m_bytes.clear();
    }
    m_parser.reset();
    m_history.clear();
    m_attitude.reset();
    m_pending.clear();
    m_hasLastSample = false;
    m_lastDeviceTimeMs = 0;
    m_lastSampleAt = Clock::now();
    m_hasStatus = false;
    m_deviceState = 0;
    m_errorFlags = 0;
    m_fwVersion = 0;
    m_hwId = 0;
    m_deviceRateHz = 0;
    m_uptimeMs = 0;
    m_statusTempC = 0.0;
    m_badFrames = 0;
    m_quatSeen = false;
    m_lastOutcomeText.clear();
    log(QStringLiteral("已清空 IMU 会话状态"));
}

void ImuWorker::emitOutcome(const CommandOutcome &outcome)
{
    m_lastOutcomeText = outcome.text;
    m_hooks.onOutcome(outcome);
}

void ImuWorker::log(const QString &line)
{
    m_hooks.onLog(line);
}

} // namespace egt::imu::application
