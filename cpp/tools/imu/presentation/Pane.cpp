#include "tools/imu/presentation/Pane.h"

#include "core/Settings.h"
#include "tools/imu/presentation/Chart.h"
#include "tools/imu/presentation/OpenSerialDialog.h"

#include <QComboBox>
#include <QDialog>
#include <QFont>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QStringList>
#include <QTime>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace egt::imu::presentation {
namespace {

QLabel *makeValueLabel(QWidget *parent)
{
    auto *label = new QLabel(QStringLiteral("--"), parent);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont mono = label->font();
    mono.setStyleHint(QFont::Monospace);
    label->setFont(mono);
    return label;
}

void addCell(QGridLayout *grid, int row, int column, const QString &title, QLabel **slot,
             QWidget *parent)
{
    auto *name = new QLabel(title, parent);
    QFont small = name->font();
    small.setPointSizeF(std::max(7.0, name->font().pointSizeF() - 0.5));
    name->setFont(small);
    *slot = makeValueLabel(parent);
    grid->addWidget(name, row, column);
    grid->addWidget(*slot, row, column + 1);
}

QString stateText(quint8 state)
{
    switch (state) {
    case 0:
        return QStringLiteral("BOOT");
    case 1:
        return QStringLiteral("IDLE");
    case 2:
        return QStringLiteral("STREAMING");
    case 3:
        return QStringLiteral("CALIBRATING");
    case 4:
        return QStringLiteral("ERROR");
    default:
        return QStringLiteral("未知(%1)").arg(state);
    }
}

QString errorFlagsText(quint8 flags)
{
    QStringList parts;
    if (flags & 0x01) {
        parts << QStringLiteral("imu_overflow");
    }
    if (flags & 0x02) {
        parts << QStringLiteral("crc_err_rx");
    }
    if (flags & 0x04) {
        parts << QStringLiteral("param_crc");
    }
    if (flags & 0x08) {
        parts << QStringLiteral("cal_failed");
    }
    if (parts.isEmpty()) {
        return QStringLiteral("无");
    }
    return parts.join(QStringLiteral(", "));
}

QString actionName(application::CommandAction action)
{
    switch (action) {
    case application::CommandAction::StartStream:
        return QStringLiteral("开始数据流");
    case application::CommandAction::StopStream:
        return QStringLiteral("停止数据流");
    case application::CommandAction::SaveParams:
        return QStringLiteral("保存参数");
    case application::CommandAction::GyroCal:
        return QStringLiteral("陀螺校准");
    case application::CommandAction::AccelCal:
        return QStringLiteral("加速度计校准");
    case application::CommandAction::SoftReset:
        return QStringLiteral("软复位");
    case application::CommandAction::ClearErrors:
        return QStringLiteral("清除错误");
    case application::CommandAction::Recenter:
        return QStringLiteral("回中");
    }
    return QStringLiteral("命令");
}

} // namespace

ImuPane::ImuPane(application::ImuApi *api, Settings *settings, QWidget *parent)
    : QWidget(parent), m_api(api), m_settings(settings)
{
    auto *layout = new QVBoxLayout(this);

    // -- source selection ----------------------------------------------------
    auto *sourceGroup = new QGroupBox(QStringLiteral("数据源"), this);
    auto *sourceLayout = new QVBoxLayout(sourceGroup);

    auto *serialRow = new QHBoxLayout();
    serialRow->addWidget(new QLabel(QStringLiteral("串口会话"), sourceGroup));
    sourceCombo = new QComboBox(sourceGroup);
    sourceCombo->setMinimumWidth(260);
    sourceCombo->setToolTip(QStringLiteral("只列出串口工具已经打开、可以旁听的会话"));
    serialRow->addWidget(sourceCombo, 1);
    refreshButton = new QPushButton(QStringLiteral("刷新"), sourceGroup);
    attachButton = new QPushButton(QStringLiteral("接入"), sourceGroup);
    openButton = new QPushButton(QStringLiteral("打开串口…"), sourceGroup);
    openButton->setToolTip(QStringLiteral("打开端口会翻转 DTR/RTS，可能复位设备"));
    detachButton = new QPushButton(QStringLiteral("断开"), sourceGroup);
    serialRow->addWidget(refreshButton);
    serialRow->addWidget(attachButton);
    serialRow->addWidget(openButton);
    serialRow->addWidget(detachButton);
    sourceLayout->addLayout(serialRow);

    auto *simulatorRow = new QHBoxLayout();
    simulatorRow->addWidget(new QLabel(QStringLiteral("内置模拟器"), sourceGroup));
    simRateCombo = new QComboBox(sourceGroup);
    simRateCombo->addItem(QStringLiteral("50 Hz"), 50);
    simRateCombo->addItem(QStringLiteral("200 Hz"), 200);
    simStartButton = new QPushButton(QStringLiteral("启动模拟"), sourceGroup);
    simStopButton = new QPushButton(QStringLiteral("停止模拟"), sourceGroup);
    simStopButton->setEnabled(false);
    simulatorRow->addWidget(simRateCombo);
    simulatorRow->addWidget(simStartButton);
    simulatorRow->addWidget(simStopButton);
    sourceStatus = new QLabel(QStringLiteral("未接入数据源"), sourceGroup);
    simulatorRow->addSpacing(12);
    simulatorRow->addWidget(sourceStatus, 1);
    sourceLayout->addLayout(simulatorRow);
    layout->addWidget(sourceGroup);

    // -- readouts ------------------------------------------------------------
    auto *dataGroup = new QGroupBox(QStringLiteral("实时数据"), this);
    auto *grid = new QGridLayout(dataGroup);
    grid->setColumnMinimumWidth(2, 18);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);
    addCell(grid, 0, 0, QStringLiteral("陀螺 X (dps)"), &gyroLabels[0], dataGroup);
    addCell(grid, 0, 2, QStringLiteral("陀螺 Y (dps)"), &gyroLabels[1], dataGroup);
    addCell(grid, 1, 0, QStringLiteral("陀螺 Z (dps)"), &gyroLabels[2], dataGroup);
    addCell(grid, 1, 2, QStringLiteral("|a| (g)"), &accelNormLabel, dataGroup);
    addCell(grid, 2, 0, QStringLiteral("加速度 X (g)"), &accelLabels[0], dataGroup);
    addCell(grid, 2, 2, QStringLiteral("加速度 Y (g)"), &accelLabels[1], dataGroup);
    addCell(grid, 3, 0, QStringLiteral("加速度 Z (g)"), &accelLabels[2], dataGroup);
    addCell(grid, 3, 2, QStringLiteral("温度 (°C)"), &tempLabel, dataGroup);
    addCell(grid, 4, 0, QStringLiteral("实测采样率 (Hz)"), &rateLabel, dataGroup);
    addCell(grid, 4, 2, QStringLiteral("设备采样率 (Hz)"), &deviceRateLabel, dataGroup);
    addCell(grid, 5, 0, QStringLiteral("采样序号"), &seqLabel, dataGroup);
    addCell(grid, 5, 2, QStringLiteral("累计丢帧"), &lostLabel, dataGroup);
    addCell(grid, 6, 0, QStringLiteral("CRC 错误"), &crcLabel, dataGroup);
    addCell(grid, 6, 2, QStringLiteral("坏帧"), &badFrameLabel, dataGroup);
    addCell(grid, 7, 0, QStringLiteral("设备状态"), &deviceStateLabel, dataGroup);
    addCell(grid, 7, 2, QStringLiteral("错误标志"), &errorFlagsLabel, dataGroup);
    addCell(grid, 8, 0, QStringLiteral("固件 / 硬件"), &versionLabel, dataGroup);
    addCell(grid, 8, 2, QStringLiteral("运行时间 (s)"), &uptimeLabel, dataGroup);
    addCell(grid, 9, 0, QStringLiteral("姿态 Roll (°)"), &rollLabel, dataGroup);
    addCell(grid, 9, 2, QStringLiteral("姿态 Pitch (°)"), &pitchLabel, dataGroup);
    addCell(grid, 10, 0, QStringLiteral("姿态 Yaw (°)"), &yawLabel, dataGroup);
    layout->addWidget(dataGroup);

    // -- device commands -----------------------------------------------------
    auto *commandGroup = new QGroupBox(QStringLiteral("设备命令"), this);
    auto *commandLayout = new QVBoxLayout(commandGroup);
    auto *commandRow1 = new QHBoxLayout();
    startStreamButton = new QPushButton(QStringLiteral("开始数据流"), commandGroup);
    stopStreamButton = new QPushButton(QStringLiteral("停止数据流"), commandGroup);
    saveParamsButton = new QPushButton(QStringLiteral("保存参数"), commandGroup);
    recenterButton = new QPushButton(QStringLiteral("回中"), commandGroup);
    commandRow1->addWidget(startStreamButton);
    commandRow1->addWidget(stopStreamButton);
    commandRow1->addWidget(saveParamsButton);
    commandRow1->addWidget(recenterButton);
    commandRow1->addStretch(1);
    commandLayout->addLayout(commandRow1);

    auto *commandRow2 = new QHBoxLayout();
    commandRow2->addWidget(new QLabel(QStringLiteral("校准时延"), commandGroup));
    gyroCalSpin = new QSpinBox(commandGroup);
    gyroCalSpin->setRange(0, 50);
    gyroCalSpin->setValue(10);
    gyroCalSpin->setSuffix(QStringLiteral(" ×100 ms"));
    gyroCalSpin->setSpecialValueText(QStringLiteral("默认 1 s"));
    gyroCalSpin->setToolTip(QStringLiteral("GYRO_CAL 的 arg：0 表示设备默认 1 s"));
    commandRow2->addWidget(gyroCalSpin);
    gyroCalButton = new QPushButton(QStringLiteral("陀螺校准"), commandGroup);
    accelCalButton = new QPushButton(QStringLiteral("加速度计校准"), commandGroup);
    clearErrorsButton = new QPushButton(QStringLiteral("清除错误"), commandGroup);
    commandRow2->addWidget(gyroCalButton);
    commandRow2->addWidget(accelCalButton);
    commandRow2->addWidget(clearErrorsButton);
    commandRow2->addStretch(1);
    commandLayout->addLayout(commandRow2);

    lastOutcomeLabel = new QLabel(QStringLiteral("最近命令结果：--"), commandGroup);
    lastOutcomeLabel->setWordWrap(true);
    commandLayout->addWidget(lastOutcomeLabel);
    layout->addWidget(commandGroup);

    // -- charts --------------------------------------------------------------
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    auto *chartColumn = new QWidget(splitter);
    auto *chartLayout = new QVBoxLayout(chartColumn);
    chartLayout->setContentsMargins(0, 0, 0, 0);
    gyroChart = new ImuChart(ImuChart::Kind::Gyro, chartColumn);
    accelChart = new ImuChart(ImuChart::Kind::Accel, chartColumn);
    chartLayout->addWidget(gyroChart, 1);
    chartLayout->addWidget(accelChart, 1);
    splitter->addWidget(chartColumn);
    splitter->setStretchFactor(0, 1);
    chartColumn->setMinimumWidth(300);
    layout->addWidget(splitter, 1);

    errorLabel = new QLabel(this);
    errorLabel->setWordWrap(true);
    errorLabel->setStyleSheet(QStringLiteral("color: #c0392b;"));
    layout->addWidget(errorLabel);

    // -- log -----------------------------------------------------------------
    auto *logGroup = new QGroupBox(QStringLiteral("日志"), this);
    auto *logLayout = new QVBoxLayout(logGroup);
    logView = new QPlainTextEdit(logGroup);
    logView->setReadOnly(true);
    logView->setMaximumBlockCount(500);
    logView->setMaximumHeight(170);
    QFont logFont = logView->font();
    logFont.setStyleHint(QFont::Monospace);
    logView->setFont(logFont);
    logLayout->addWidget(logView);
    layout->addWidget(logGroup);

    connect(refreshButton, &QPushButton::clicked, this, &ImuPane::refreshSources);
    connect(attachButton, &QPushButton::clicked, this, &ImuPane::attachSelected);
    connect(openButton, &QPushButton::clicked, this, &ImuPane::openSerial);
    connect(detachButton, &QPushButton::clicked, this, &ImuPane::detachSource);
    connect(simStartButton, &QPushButton::clicked, this, &ImuPane::startSimulator);
    connect(simStopButton, &QPushButton::clicked, this, &ImuPane::stopSimulator);
    connect(startStreamButton, &QPushButton::clicked, this, &ImuPane::sendStartStream);
    connect(stopStreamButton, &QPushButton::clicked, this, &ImuPane::sendStopStream);
    connect(saveParamsButton, &QPushButton::clicked, this, &ImuPane::sendSaveParams);
    connect(recenterButton, &QPushButton::clicked, this, &ImuPane::sendRecenter);
    connect(gyroCalButton, &QPushButton::clicked, this, &ImuPane::sendGyroCal);
    connect(accelCalButton, &QPushButton::clicked, this, &ImuPane::sendAccelCal);
    connect(clearErrorsButton, &QPushButton::clicked, this, &ImuPane::sendClearErrors);

    if (m_settings != nullptr) {
        const int rate = m_settings->intValue(QStringLiteral("imu/rate"), 200);
        const int index = simRateCombo->findData(rate);
        simRateCombo->setCurrentIndex(index >= 0 ? index : simRateCombo->findData(200));
        m_savedSource = m_settings->stringValue(QStringLiteral("imu/source"));
    }

    updateCommandEnabled();
    refreshSources();
}

ImuPane::~ImuPane() = default;

QString ImuPane::selectedSourceId() const
{
    return sourceCombo->currentData().toString();
}

void ImuPane::refreshSources()
{
    if (m_api == nullptr || sourceCombo == nullptr) {
        return;
    }
    const QString keep = selectedSourceId().isEmpty() ? m_savedSource : selectedSourceId();
    try {
        const QList<application::SourceChoice> choices = m_api->listSources();
        sourceCombo->blockSignals(true);
        sourceCombo->clear();
        sourceCombo->addItem(QStringLiteral("（选择已打开的串口会话）"), QString());
        int restore = 0;
        for (const application::SourceChoice &choice : choices) {
            sourceCombo->addItem(choice.label, choice.id);
            if (!keep.isEmpty() && choice.id == keep) {
                restore = sourceCombo->count() - 1;
            }
        }
        sourceCombo->setCurrentIndex(restore);
        sourceCombo->blockSignals(false);
        if (choices.isEmpty() && !m_hasSource) {
            sourceStatus->setText(QStringLiteral("没有可接入的会话；可在串口工具中打开，或直接启动模拟器"));
        }
    } catch (const std::exception &error) {
        sourceCombo->blockSignals(false);
        showError(QStringLiteral("刷新串口会话失败：%1").arg(QString::fromUtf8(error.what())));
    } catch (...) {
        sourceCombo->blockSignals(false);
        showError(QStringLiteral("刷新串口会话失败：未知错误"));
    }
}

void ImuPane::attachSelected()
{
    if (m_api == nullptr) {
        return;
    }
    const QString id = selectedSourceId();
    if (id.isEmpty()) {
        showError(QStringLiteral("请先选择一个已打开的串口会话"));
        return;
    }
    try {
        m_api->attachSource(id);
        m_savedSource = id;
        saveSetting(QStringLiteral("imu/source"), id);
        errorLabel->clear();
        appendLog(QStringLiteral("已接入串口会话 %1").arg(id));
        refreshSources();
    } catch (const std::exception &error) {
        showError(QStringLiteral("接入失败：%1").arg(QString::fromUtf8(error.what())));
    } catch (...) {
        showError(QStringLiteral("接入失败：未知错误"));
    }
}

void ImuPane::openSerial()
{
    if (m_api == nullptr) {
        return;
    }
    const int savedBaud = m_settings != nullptr
                              ? m_settings->intValue(QStringLiteral("imu/baud"), 460800)
                              : 460800;
    OpenSerialDialog dialog(QString::number(savedBaud), this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    try {
        const QString sessionId =
            m_api->openSerial(dialog.endpoint(), dialog.baudRate(), dialog.capture());
        saveSetting(QStringLiteral("imu/baud"), dialog.baudRate());
        saveSetting(QStringLiteral("imu/source"), sessionId);
        m_savedSource = sessionId;
        errorLabel->clear();
        appendLog(QStringLiteral("已打开串口 %1 @ %2 baud（会话 %3）")
                      .arg(dialog.endpoint())
                      .arg(dialog.baudRate())
                      .arg(sessionId));
        refreshSources();
    } catch (const std::exception &error) {
        showError(QStringLiteral("打开串口失败：%1").arg(QString::fromUtf8(error.what())));
    } catch (...) {
        showError(QStringLiteral("打开串口失败：未知错误"));
    }
}

void ImuPane::detachSource()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        m_api->detachSource();
        appendLog(QStringLiteral("已断开数据源（只关闭本工具打开的串口）"));
        refreshSources();
    } catch (const std::exception &error) {
        showError(QStringLiteral("断开失败：%1").arg(QString::fromUtf8(error.what())));
    }
}

void ImuPane::startSimulator()
{
    if (m_api == nullptr) {
        return;
    }
    const int rate = simRateCombo->currentData().toInt();
    try {
        m_api->startSimulator(rate);
        saveSetting(QStringLiteral("imu/rate"), rate);
        appendLog(QStringLiteral("模拟器已启动（%1 Hz）").arg(rate));
        errorLabel->clear();
    } catch (const std::exception &error) {
        showError(QStringLiteral("启动模拟器失败：%1").arg(QString::fromUtf8(error.what())));
    } catch (...) {
        showError(QStringLiteral("启动模拟器失败：未知错误"));
    }
}

void ImuPane::stopSimulator()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        m_api->stopSimulator();
        appendLog(QStringLiteral("模拟器已停止"));
    } catch (const std::exception &error) {
        showError(QStringLiteral("停止模拟器失败：%1").arg(QString::fromUtf8(error.what())));
    }
}

void ImuPane::sendAction(application::CommandAction action, int arg)
{
    if (m_api == nullptr) {
        return;
    }
    try {
        m_api->sendCommand(action, arg);
    } catch (const std::exception &error) {
        showError(QStringLiteral("%1失败：%2")
                      .arg(actionName(action), QString::fromUtf8(error.what())));
    } catch (...) {
        showError(QStringLiteral("%1失败：未知错误").arg(actionName(action)));
    }
}

void ImuPane::sendStartStream()
{
    sendAction(application::CommandAction::StartStream);
}

void ImuPane::sendStopStream()
{
    sendAction(application::CommandAction::StopStream);
}

void ImuPane::sendSaveParams()
{
    sendAction(application::CommandAction::SaveParams);
}

void ImuPane::sendRecenter()
{
    sendAction(application::CommandAction::Recenter);
}

void ImuPane::sendGyroCal()
{
    sendAction(application::CommandAction::GyroCal, gyroCalSpin->value());
}

void ImuPane::sendAccelCal()
{
    sendAction(application::CommandAction::AccelCal);
}

void ImuPane::sendClearErrors()
{
    sendAction(application::CommandAction::ClearErrors);
}

void ImuPane::applySnapshot(const application::ImuSnapshot &snapshot)
{
    m_hasSource = snapshot.hasSource;
    m_simulatorActive = snapshot.simulator;
    const bool live = snapshot.hasSample;

    QString status;
    if (snapshot.hasSource) {
        status = QStringLiteral("已接入：%1")
                     .arg(snapshot.sourceLabel.isEmpty() ? QStringLiteral("未知来源")
                                                         : snapshot.sourceLabel);
        if (snapshot.simulator) {
            status += QStringLiteral("（模拟）");
        }
        status += snapshot.streamActive ? QStringLiteral(" · 数据流中")
                                        : QStringLiteral(" · 等待数据");
    } else {
        status = snapshot.hasSample ? QStringLiteral("未接入（显示最后一次数据）")
                                    : QStringLiteral("未接入数据源");
    }
    sourceStatus->setText(status);
    simStopButton->setEnabled(m_simulatorActive);

    auto setNumber = [live](QLabel *label, double value, int decimals) {
        label->setText(live ? QString::number(value, 'f', decimals) : QStringLiteral("--"));
    };
    for (int axis = 0; axis < 3; ++axis) {
        setNumber(gyroLabels[axis], snapshot.gyroDps[axis], 2);
        setNumber(accelLabels[axis], snapshot.accelG[axis], 3);
    }
    setNumber(accelNormLabel, snapshot.accelNormG, 3);
    if (live || snapshot.hasStatus) {
        tempLabel->setText(QString::number(snapshot.tempC, 'f', 2));
    } else {
        tempLabel->setText(QStringLiteral("--"));
    }
    rateLabel->setText(snapshot.rateHz > 0.0 ? QString::number(snapshot.rateHz, 'f', 1)
                                             : QStringLiteral("--"));
    deviceRateLabel->setText(snapshot.hasStatus
                                 ? QString::number(snapshot.deviceRateHz)
                                 : QStringLiteral("--"));
    seqLabel->setText(live ? QString::number(snapshot.lastSample.sampleSeq)
                           : QStringLiteral("--"));
    lostLabel->setText(QString::number(snapshot.lostSamples));
    crcLabel->setText(QString::number(snapshot.crcErrors));
    badFrameLabel->setText(QString::number(snapshot.badFrames));
    deviceStateLabel->setText(snapshot.hasStatus ? stateText(snapshot.deviceState)
                                                 : QStringLiteral("--"));
    errorFlagsLabel->setText(
        snapshot.hasStatus
            ? QStringLiteral("0x%1 · %2")
                  .arg(snapshot.errorFlags, 2, 16, QLatin1Char('0'))
                  .arg(errorFlagsText(snapshot.errorFlags))
            : QStringLiteral("--"));
    versionLabel->setText(
        snapshot.hasStatus
            ? QStringLiteral("v%1.%2 / hw 0x%3")
                  .arg(snapshot.fwVersion >> 8)
                  .arg(snapshot.fwVersion & 0xFF)
                  .arg(snapshot.hwId, 4, 16, QLatin1Char('0'))
            : QStringLiteral("--"));
    uptimeLabel->setText(snapshot.hasStatus
                             ? QString::number(snapshot.uptimeMs / 1000.0, 'f', 1)
                             : QStringLiteral("--"));
    setNumber(rollLabel, snapshot.attitudeDeg[0], 1);
    setNumber(pitchLabel, snapshot.attitudeDeg[1], 1);
    setNumber(yawLabel, snapshot.attitudeDeg[2], 1);

    if (!snapshot.lastOutcome.isEmpty()) {
        lastOutcomeLabel->setText(QStringLiteral("最近命令结果：%1").arg(snapshot.lastOutcome));
    }

    if (gyroChart != nullptr) {
        gyroChart->setSamples(snapshot.window);
    }
    if (accelChart != nullptr) {
        accelChart->setSamples(snapshot.window);
    }
    updateCommandEnabled();
}

void ImuPane::applyOutcome(const application::CommandOutcome &outcome)
{
    if (lastOutcomeLabel != nullptr) {
        lastOutcomeLabel->setText(QStringLiteral("最近命令结果：%1").arg(outcome.text));
    }
    appendLog(outcome.text);
    const bool failed = outcome.kind == application::OutcomeKind::Timeout
        || outcome.kind == application::OutcomeKind::AckRejected
        || outcome.kind == application::OutcomeKind::SendFailed;
    if (failed) {
        if (errorLabel != nullptr) {
            errorLabel->setText(outcome.text);
        }
    } else if (errorLabel != nullptr) {
        errorLabel->clear();
    }
}

void ImuPane::appendLog(const QString &line)
{
    if (logView == nullptr || line.isEmpty()) {
        return;
    }
    const QString stamp = QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    logView->appendPlainText(QStringLiteral("[%1] %2").arg(stamp, line));
}

void ImuPane::showOverflow(int dropped)
{
    appendLog(QStringLiteral("显示桥溢出，丢弃 %1 条事件").arg(dropped));
}

void ImuPane::startSimulatorDemo()
{
    if (simRateCombo == nullptr) {
        return;
    }
    const int index = simRateCombo->findData(200);
    if (index >= 0) {
        simRateCombo->setCurrentIndex(index);
    }
    startSimulator();
}

void ImuPane::showError(const QString &message)
{
    if (errorLabel != nullptr) {
        errorLabel->setText(message);
    }
    appendLog(QStringLiteral("错误：%1").arg(message));
}

void ImuPane::saveSetting(const QString &key, const QVariant &value)
{
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(key, value);
    } catch (const std::exception &error) {
        appendLog(QStringLiteral("设置 %1 未保存：%2")
                      .arg(key, QString::fromUtf8(error.what())));
    }
}

void ImuPane::updateCommandEnabled()
{
    const bool enabled = m_hasSource;
    for (QPushButton *button : {startStreamButton, stopStreamButton, saveParamsButton,
                                recenterButton, gyroCalButton, accelCalButton,
                                clearErrorsButton}) {
        if (button != nullptr) {
            button->setEnabled(enabled);
        }
    }
}

} // namespace egt::imu::presentation
