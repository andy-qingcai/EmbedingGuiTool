#include "tools/imu/application/Service.h"

#include "tools/imu/domain/Commands.h"

#include <QMetaObject>

#include <algorithm>
#include <stdexcept>

namespace egt::imu::application {
namespace {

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

domain::CommandCode codeFor(CommandAction action)
{
    switch (action) {
    case CommandAction::StartStream:
        return domain::CommandCode::StartStream;
    case CommandAction::StopStream:
        return domain::CommandCode::StopStream;
    case CommandAction::SaveParams:
        return domain::CommandCode::SaveParams;
    case CommandAction::GyroCal:
        return domain::CommandCode::GyroCal;
    case CommandAction::AccelCal:
        return domain::CommandCode::AccelCal;
    case CommandAction::SoftReset:
        return domain::CommandCode::SoftReset;
    case CommandAction::ClearErrors:
        return domain::CommandCode::ClearErrors;
    case CommandAction::Recenter:
        return domain::CommandCode::Recenter;
    }
    return domain::CommandCode::StartStream;
}

} // namespace

ImuService::ImuService(std::unique_ptr<ImuSourcePort> serial,
                       std::unique_ptr<SimulatorPort> simulator, QObject *parent)
    : QObject(parent), m_serial(std::move(serial)), m_simulator(std::move(simulator))
{
    ImuWorker::Hooks hooks;
    hooks.onSnapshot = [this](const ImuSnapshot &snapshot) { handleSnapshot(snapshot); };
    hooks.onOutcome = [this](const CommandOutcome &outcome) { handleOutcome(outcome); };
    hooks.onLog = [this](const QString &line) { handleLog(line); };
    hooks.onResend = [this](const QByteArray &frame) { routeResend(frame); };
    m_worker = std::make_unique<ImuWorker>(std::move(hooks));
    m_worker->start();

    if (m_serial != nullptr) {
        m_serial->setListener(this);
    }
    if (m_simulator != nullptr) {
        m_simulator->setListener(this);
    }
}

ImuService::~ImuService()
{
    shutdown();
}

void ImuService::requireAlive() const
{
    if (m_shutDown) {
        throw std::runtime_error("IMU 工具已关闭");
    }
}

QList<SourceChoice> ImuService::listSources()
{
    return m_serial != nullptr ? m_serial->choices() : QList<SourceChoice>();
}

bool ImuService::isEndpointBusy(const QString &endpoint)
{
    return m_serial != nullptr && m_serial->isEndpointBusy(endpoint);
}

void ImuService::markAttached(const QString &label, bool simulator)
{
    m_attached = true;
    m_simulatorActive = simulator;
    m_activeLabel = label;
}

void ImuService::detachSerialOnly()
{
    if (m_serial != nullptr) {
        m_serial->detach();
    }
    if (m_attached && m_worker) {
        m_worker->setSource(false, QString(), false);
    }
    m_attached = false;
    m_activeLabel.clear();
}

void ImuService::stopSimulatorOnly()
{
    if (m_simulator != nullptr) {
        m_simulator->stop();
    }
    if (m_attached && m_worker) {
        m_worker->setSource(false, QString(), false);
    }
    m_simulatorActive = false;
    m_attached = false;
    m_activeLabel.clear();
}

void ImuService::attachSource(const QString &choiceId)
{
    requireAlive();
    if (m_serial == nullptr) {
        throw std::runtime_error("串口服务不可用");
    }
    if (choiceId.isEmpty()) {
        throw std::runtime_error("未选择串口会话");
    }
    if (m_simulatorActive) {
        stopSimulatorOnly();
    }
    detachSerialOnly();

    QString error;
    if (!m_serial->attach(choiceId, &error)) {
        throw std::runtime_error(
            QStringLiteral("接入串口会话失败：%1")
                .arg(error.isEmpty() ? choiceId : error)
                .toStdString());
    }
    m_worker->resetSession();
    markAttached(m_serial->activeLabel(), false);
    m_worker->setSource(true, m_activeLabel, false);
}

QString ImuService::openSerial(const QString &endpoint, int baudRate, bool capture)
{
    requireAlive();
    if (m_serial == nullptr) {
        throw std::runtime_error("串口服务不可用");
    }
    if (m_simulatorActive) {
        stopSimulatorOnly();
    }
    detachSerialOnly();

    QString error;
    const QString sessionId = m_serial->openAndAttach(endpoint, baudRate, capture, &error);
    if (sessionId.isEmpty()) {
        throw std::runtime_error(QStringLiteral("打开串口失败：%1")
                                     .arg(error.isEmpty() ? endpoint : error)
                                     .toStdString());
    }
    m_worker->resetSession();
    markAttached(m_serial->activeLabel(), false);
    m_worker->setSource(true, m_activeLabel, false);
    return sessionId;
}

void ImuService::detachSource()
{
    if (m_shutDown) {
        return;
    }
    if (m_simulatorActive) {
        stopSimulatorOnly();
    }
    detachSerialOnly();
}

void ImuService::startSimulator(int rateHz)
{
    requireAlive();
    if (m_simulator == nullptr) {
        throw std::runtime_error("模拟器不可用");
    }
    if (rateHz < 50 || rateHz > 1000) {
        throw std::runtime_error("模拟器采样率必须在 50..1000 Hz 之间");
    }
    if (m_serial != nullptr) {
        m_serial->detach();
    }
    m_worker->setSource(false, QString(), false);
    m_simulator->start(rateHz);
    m_worker->resetSession();
    markAttached(m_simulator->label(), true);
    m_worker->setSource(true, m_activeLabel, true);
}

void ImuService::stopSimulator()
{
    if (m_shutDown) {
        return;
    }
    if (!m_simulatorActive) {
        return;
    }
    stopSimulatorOnly();
}

bool ImuService::simulatorActive() const
{
    return m_simulatorActive;
}

void ImuService::sendCommand(CommandAction action, int arg)
{
    requireAlive();
    if (!m_attached) {
        throw std::runtime_error("尚未接入数据源，无法发送命令");
    }
    const quint8 argByte = action == CommandAction::GyroCal
                               ? static_cast<quint8>(std::clamp(arg, 0, 255))
                               : static_cast<quint8>(0);
    const quint8 seq = m_nextSeq++;
    const QByteArray frame = domain::buildCommand(codeFor(action), argByte, seq);

    if (!m_worker->trackCommand(action, static_cast<quint8>(domain::FrameType::Command), seq,
                                frame)) {
        throw std::runtime_error(QStringLiteral("发送%1失败：工作线程未响应")
                                     .arg(actionText(action))
                                     .toStdString());
    }

    QString error;
    qint64 written = -1;
    if (m_simulatorActive && m_simulator != nullptr) {
        written = m_simulator->send(frame);
    } else if (m_serial != nullptr) {
        written = m_serial->send(frame, &error);
    }
    if (written != static_cast<qint64>(frame.size())) {
        m_worker->cancelCommand(seq);
        throw std::runtime_error(QStringLiteral("发送%1失败：%2")
                                     .arg(actionText(action))
                                     .arg(error.isEmpty() ? QStringLiteral("写入未完成") : error)
                                     .toStdString());
    }
}

ImuSnapshot ImuService::snapshot()
{
    ImuSnapshot snapshot = m_worker ? m_worker->snapshot() : ImuSnapshot();
    snapshot.hasSource = m_attached;
    snapshot.simulator = m_simulatorActive;
    snapshot.sourceLabel = m_activeLabel;
    return snapshot;
}

Unsubscribe ImuService::subscribe(ImuListener *listener)
{
    if (listener == nullptr) {
        return {};
    }
    {
        std::lock_guard<std::mutex> lock(m_listenersMutex);
        if (std::find(m_listeners.begin(), m_listeners.end(), listener) == m_listeners.end()) {
            m_listeners.push_back(listener);
        }
    }
    return [this, listener] {
        std::lock_guard<std::mutex> lock(m_listenersMutex);
        m_listeners.erase(std::remove(m_listeners.begin(), m_listeners.end(), listener),
                          m_listeners.end());
    };
}

void ImuService::handleSnapshot(const ImuSnapshot &snapshot)
{
    // Called on the worker thread. Listeners only enqueue; the lock makes
    // unsubscribe wait for in-flight calls.
    std::lock_guard<std::mutex> lock(m_listenersMutex);
    for (ImuListener *listener : m_listeners) {
        listener->onSnapshot(snapshot);
    }
}

void ImuService::handleOutcome(const CommandOutcome &outcome)
{
    std::lock_guard<std::mutex> lock(m_listenersMutex);
    for (ImuListener *listener : m_listeners) {
        listener->onOutcome(outcome);
    }
}

void ImuService::handleLog(const QString &line)
{
    std::lock_guard<std::mutex> lock(m_listenersMutex);
    for (ImuListener *listener : m_listeners) {
        listener->onLog(line);
    }
}

void ImuService::routeResend(const QByteArray &frame)
{
    // Worker -> GUI: the serial tool's send path belongs to the GUI thread.
    QMetaObject::invokeMethod(
        this,
        [this, frame] {
            if (m_shutDown) {
                return;
            }
            QString error;
            if (m_simulatorActive && m_simulator != nullptr) {
                m_simulator->send(frame);
            } else if (m_serial != nullptr) {
                m_serial->send(frame, &error);
            }
        },
        Qt::QueuedConnection);
}

void ImuService::onSourceBytes(const QByteArray &bytes)
{
    // Source thread: enqueue only. `m_worker` is detached from the source
    // before shutdown resets it.
    if (m_worker) {
        m_worker->ingest(bytes);
    }
}

void ImuService::shutdown(double timeoutS)
{
    if (m_shutDown) {
        return;
    }
    m_shutDown = true;

    if (m_simulator != nullptr) {
        m_simulator->stop();
    }
    if (m_serial != nullptr) {
        m_serial->detach();
    }
    if (m_simulator != nullptr) {
        m_simulator->setListener(nullptr);
    }
    if (m_serial != nullptr) {
        m_serial->setListener(nullptr);
    }
    if (m_worker) {
        m_worker->stop(timeoutS);
        m_worker.reset();
    }

    std::lock_guard<std::mutex> lock(m_listenersMutex);
    m_listeners.clear();
    m_simulatorActive = false;
    m_attached = false;
    m_activeLabel.clear();
}

} // namespace egt::imu::application
