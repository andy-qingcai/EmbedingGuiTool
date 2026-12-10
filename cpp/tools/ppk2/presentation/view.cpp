#include "tools/ppk2/presentation/view.h"

#include "tools/ppk2/domain/model.h"
#include "tools/ppk2/presentation/chart.h"

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QMetaObject>
#include <QPalette>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <thread>

namespace egt::ppk2::presentation {

namespace {

QString stateBadge(application::ProbeState state)
{
    switch (state) {
    case application::ProbeState::Disconnected:
        return QStringLiteral("● 未连接");
    case application::ProbeState::Connecting:
        return QStringLiteral("● 连接中…");
    case application::ProbeState::Connected:
        return QStringLiteral("● 已连接");
    case application::ProbeState::Streaming:
        return QStringLiteral("● 测量中");
    case application::ProbeState::Error:
        return QStringLiteral("● 错误");
    }
    return QStringLiteral("● 未连接");
}

QString stateColor(application::ProbeState state)
{
    switch (state) {
    case application::ProbeState::Disconnected:
        return QStringLiteral("#6e7781");
    case application::ProbeState::Connecting:
        return QStringLiteral("#9a6700");
    case application::ProbeState::Connected:
        return QStringLiteral("#1a7f37");
    case application::ProbeState::Streaming:
        return QStringLiteral("#0969da");
    case application::ProbeState::Error:
        return QStringLiteral("#cf222e");
    }
    return QStringLiteral("#6e7781");
}

QString exceptionText(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

} // namespace

bool defaultConfirmer(const QString &title, const QString &message)
{
    const auto answer = QMessageBox::question(nullptr, title, message,
                                              QMessageBox::Yes | QMessageBox::No,
                                              QMessageBox::No);
    return answer == QMessageBox::Yes;
}

void defaultNotifier(const QString &title, const QString &message)
{
    QMessageBox::warning(nullptr, title, message, QMessageBox::Ok);
}

Ppk2ToolPane::Ppk2ToolPane(std::shared_ptr<application::Ppk2Api> api, Confirmer confirmer,
                           Notifier notifier, QWidget *parent)
    : QWidget(parent)
    , m_api(std::move(api))
    , m_confirmer(confirmer ? std::move(confirmer) : defaultConfirmer)
    , m_notifier(notifier ? std::move(notifier) : defaultNotifier)
{
    buildUi();
    applySnapshotControls(makeDisconnectedSnapshot());
}

Ppk2ToolPane::~Ppk2ToolPane()
{
    m_alive->store(false);
}

void Ppk2ToolPane::buildUi()
{
    m_statusBadge = new QLabel(this);
    m_statusBadge->setObjectName(QStringLiteral("statusBadge"));
    m_deviceLabel = new QLabel(QStringLiteral("未连接设备"), this);
    m_deviceLabel->setObjectName(QStringLiteral("deviceLabel"));
    m_deviceCombo = new QComboBox(this);
    m_deviceCombo->setObjectName(QStringLiteral("deviceCombo"));
    m_deviceCombo->setEditable(true);
    m_deviceCombo->setInsertPolicy(QComboBox::NoInsert);
    if (m_deviceCombo->lineEdit()) {
        m_deviceCombo->lineEdit()->setPlaceholderText(
            QStringLiteral("选择设备，或手动输入端口"));
    }
    m_deviceCombo->addItem(QStringLiteral("未枚举"), QVariant());
    m_refreshButton = new QPushButton(QStringLiteral("刷新"), this);
    m_refreshButton->setObjectName(QStringLiteral("refreshButton"));
    m_refreshButton->setToolTip(QStringLiteral(
        "扫描会打开每个“看起来是 Nordic 设备”的串口（含 nRF52 DK 等开发板），"
        "翻转 DTR 并写入一个 0x19 字节；不会自动连接 PPK2"));
    m_connectButton = new QPushButton(QStringLiteral("连接"), this);
    m_connectButton->setObjectName(QStringLiteral("connectButton"));
    m_disconnectButton = new QPushButton(QStringLiteral("断开"), this);
    m_disconnectButton->setObjectName(QStringLiteral("disconnectButton"));

    auto *row0 = new QHBoxLayout();
    row0->addWidget(m_statusBadge);
    row0->addWidget(m_deviceLabel);
    row0->addStretch(1);
    row0->addWidget(m_deviceCombo, 1);
    row0->addWidget(m_refreshButton);
    row0->addWidget(m_connectButton);
    row0->addWidget(m_disconnectButton);

    m_modeCombo = new QComboBox(this);
    m_modeCombo->setObjectName(QStringLiteral("modeCombo"));
    m_modeCombo->addItem(domain::modeLabel(domain::MeasurementMode::Ampere),
                         static_cast<int>(domain::MeasurementMode::Ampere));
    m_modeCombo->addItem(domain::modeLabel(domain::MeasurementMode::Source),
                         static_cast<int>(domain::MeasurementMode::Source));
    m_sourceSpin = new QSpinBox(this);
    m_sourceSpin->setObjectName(QStringLiteral("sourceSpin"));
    m_sourceSpin->setRange(domain::kVddMinMv, domain::kVddMaxMv);
    m_sourceSpin->setValue(3300);
    m_sourceSpin->setSuffix(QStringLiteral(" mV"));
    m_sourceSpin->setToolTip(QStringLiteral("源表 (SOURCE) 模式的稳压器输出电压"));
    m_setVoltageButton = new QPushButton(QStringLiteral("设置电压"), this);
    m_setVoltageButton->setObjectName(QStringLiteral("setVoltageButton"));
    m_dutButton = new QPushButton(QStringLiteral("DUT 上电"), this);
    m_dutButton->setObjectName(QStringLiteral("dutButton"));
    m_vddSpin = new QSpinBox(this);
    m_vddSpin->setObjectName(QStringLiteral("vddSpin"));
    m_vddSpin->setRange(domain::kVddMinMv, domain::kVddMaxMv);
    m_vddSpin->setValue(5000);
    m_vddSpin->setSuffix(QStringLiteral(" mV"));
    m_vddSpin->setToolTip(QStringLiteral("VDD 估计值：电流表模式下参与功率换算"));

    auto *row1 = new QHBoxLayout();
    row1->addWidget(new QLabel(QStringLiteral("模式"), this));
    row1->addWidget(m_modeCombo);
    row1->addWidget(m_sourceSpin);
    row1->addWidget(m_setVoltageButton);
    row1->addWidget(m_dutButton);
    row1->addWidget(new QLabel(QStringLiteral("VDD"), this));
    row1->addWidget(m_vddSpin);

    m_spikeCheckbox = new QCheckBox(QStringLiteral("尖峰滤波"), this);
    m_spikeCheckbox->setObjectName(QStringLiteral("spikeCheckbox"));
    m_spikeCheckbox->setChecked(true);
    m_rangeCombo = new QComboBox(this);
    m_rangeCombo->setObjectName(QStringLiteral("rangeCombo"));
    m_rangeCombo->addItem(QStringLiteral("量程：自动"), -1);
    for (int value = 0; value < 5; ++value) {
        m_rangeCombo->addItem(QStringLiteral("量程 %1").arg(value), value);
    }
    m_startButton = new QPushButton(QStringLiteral("开始测量"), this);
    m_startButton->setObjectName(QStringLiteral("startButton"));
    m_stopButton = new QPushButton(QStringLiteral("停止测量"), this);
    m_stopButton->setObjectName(QStringLiteral("stopButton"));

    auto *row2 = new QHBoxLayout();
    row2->addWidget(m_spikeCheckbox);
    row2->addWidget(m_rangeCombo);
    row2->addStretch(1);
    row2->addWidget(m_startButton);
    row2->addWidget(m_stopButton);

    m_chart = new PowerChart(this);
    m_chart->setObjectName(QStringLiteral("chart"));
    m_chart->setEnvelope(&m_envelope);

    m_windowCombo = new QComboBox(this);
    m_windowCombo->setObjectName(QStringLiteral("windowCombo"));
    m_windowCombo->addItem(QStringLiteral("时间窗 1 s"), 1.0);
    m_windowCombo->addItem(QStringLiteral("时间窗 5 s"), 5.0);
    m_windowCombo->addItem(QStringLiteral("时间窗 30 s"), 30.0);
    m_windowCombo->addItem(QStringLiteral("时间窗 全部"), -1.0);
    m_windowCombo->setCurrentIndex(1);
    m_logCheckbox = new QCheckBox(QStringLiteral("对数轴"), this);
    m_logCheckbox->setObjectName(QStringLiteral("logCheckbox"));
    m_refreshCombo = new QComboBox(this);
    m_refreshCombo->setObjectName(QStringLiteral("refreshCombo"));
    m_refreshCombo->addItem(QStringLiteral("刷新 60 Hz"), 60);
    m_refreshCombo->addItem(QStringLiteral("刷新 30 Hz"), 30);
    m_refreshCombo->setToolTip(QStringLiteral("图表重绘频率，与采样率解耦"));

    auto *chartRow = new QHBoxLayout();
    chartRow->addWidget(m_windowCombo);
    chartRow->addWidget(m_refreshCombo);
    chartRow->addWidget(m_logCheckbox);
    chartRow->addStretch(1);

    auto makeLabel = [this](const QString &text, const QString &name) {
        auto *label = new QLabel(text, this);
        label->setObjectName(name);
        return label;
    };
    m_samplesLabel = makeLabel(QStringLiteral("样本 0"), QStringLiteral("samplesLabel"));
    m_durationLabel = makeLabel(QStringLiteral("时长 0.00 s"), QStringLiteral("durationLabel"));
    m_meanLabel = makeLabel(QStringLiteral("均值 –"), QStringLiteral("meanLabel"));
    m_minLabel = makeLabel(QStringLiteral("最小 –"), QStringLiteral("minLabel"));
    m_maxLabel = makeLabel(QStringLiteral("最大 –"), QStringLiteral("maxLabel"));
    m_chargeLabel = makeLabel(QStringLiteral("电量 0 µC"), QStringLiteral("chargeLabel"));
    m_energyLabel = makeLabel(QStringLiteral("能量 0 µJ"), QStringLiteral("energyLabel"));
    m_missedLabel = makeLabel(QStringLiteral("丢样 0（0.0%）"), QStringLiteral("missedLabel"));
    m_rateLabel = makeLabel(QStringLiteral("实测采样率 –"), QStringLiteral("rateLabel"));
    m_captureLabel = makeLabel(QStringLiteral("落盘：开始测量后自动保存"),
                               QStringLiteral("captureLabel"));
    m_captureLabel->setToolTip(QStringLiteral("每次测量自动写入工作区 sessions 目录（npz）"));

    auto *statsGrid = new QGridLayout();
    statsGrid->addWidget(m_samplesLabel, 0, 0);
    statsGrid->addWidget(m_durationLabel, 0, 1);
    statsGrid->addWidget(m_meanLabel, 0, 2);
    statsGrid->addWidget(m_minLabel, 0, 3);
    statsGrid->addWidget(m_maxLabel, 0, 4);
    statsGrid->addWidget(m_chargeLabel, 1, 0);
    statsGrid->addWidget(m_energyLabel, 1, 1);
    statsGrid->addWidget(m_missedLabel, 1, 2);
    statsGrid->addWidget(m_rateLabel, 1, 3);
    statsGrid->addWidget(m_captureLabel, 1, 4);

    m_uncalLabel = makeLabel(QStringLiteral("⚠ 设备未校准，读数按出厂缺省系数换算"),
                             QStringLiteral("uncalLabel"));
    m_uncalLabel->setWordWrap(true);
    m_uncalLabel->setStyleSheet(QStringLiteral("color: #9a6700;"));
    m_uncalLabel->hide();

    m_noticeLabel = makeLabel(QString(), QStringLiteral("noticeLabel"));
    m_noticeLabel->setWordWrap(true);
    m_noticeLabel->setStyleSheet(QStringLiteral("color: #9a6700;"));
    m_noticeLabel->hide();

    m_powerNoticeLabel = makeLabel(
        QStringLiteral("⚠ 无法确认被测设备已断电：断开连接不会切断 PPK2 的供电。"
                       "需要断电请重新连接后操作。"),
        QStringLiteral("powerNoticeLabel"));
    m_powerNoticeLabel->setWordWrap(true);
    m_powerNoticeLabel->setStyleSheet(QStringLiteral("color: #cf222e;"));
    m_powerNoticeLabel->hide();

    m_errorLabel = makeLabel(QString(), QStringLiteral("errorLabel"));
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setStyleSheet(QStringLiteral("color: #cf222e;"));
    m_errorLabel->hide();

    m_selectionLabel = makeLabel(QString(), QStringLiteral("selectionLabel"));
    m_selectionLabel->setWordWrap(true);
    m_selectionLabel->setStyleSheet(QStringLiteral("color: #0969da;"));
    m_selectionLabel->hide();

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row0);
    layout->addLayout(row1);
    layout->addLayout(row2);
    layout->addWidget(m_chart, 1);
    layout->addLayout(chartRow);
    layout->addLayout(statsGrid);
    layout->addWidget(m_selectionLabel);
    layout->addWidget(m_uncalLabel);
    layout->addWidget(m_powerNoticeLabel);
    layout->addWidget(m_noticeLabel);
    layout->addWidget(m_errorLabel);

    connect(m_refreshButton, &QPushButton::clicked, this, [this] { onRefreshClicked(); });
    connect(m_connectButton, &QPushButton::clicked, this, [this] { onConnectClicked(); });
    connect(m_disconnectButton, &QPushButton::clicked, this,
            [this] { onDisconnectClicked(); });
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { onModeChanged(); });
    connect(m_setVoltageButton, &QPushButton::clicked, this,
            [this] { onSetVoltageClicked(); });
    connect(m_dutButton, &QPushButton::clicked, this, [this] { onDutPowerClicked(); });
    connect(m_vddSpin, &QSpinBox::valueChanged, this,
            [this](int value) { onVddChanged(value); });
    connect(m_spikeCheckbox, &QCheckBox::toggled, this,
            [this](bool on) { onSpikeToggled(on); });
    connect(m_rangeCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { onRangeChanged(); });
    connect(m_startButton, &QPushButton::clicked, this, [this] { onStartClicked(); });
    connect(m_stopButton, &QPushButton::clicked, this, [this] { onStopClicked(); });
    connect(m_windowCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { onWindowChanged(); });
    connect(m_logCheckbox, &QCheckBox::toggled, m_chart, &PowerChart::setLogScale);
    connect(m_refreshCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this]() {
                const int hz = m_refreshCombo->currentData().toInt();
                m_chart->setRefreshIntervalMs(1000 / std::max(1, hz));
            });
    connect(m_chart, &PowerChart::selectionChanged, this,
            [this](const RangeStats &stats, double startS, double endS) {
                QString text = QStringLiteral("选区 %1–%2")
                                   .arg(formatTimeS(startS), formatTimeS(endS));
                if (stats.has) {
                    text += QStringLiteral(" · 均值 %1 · 电荷 %2 µC · 有效 %3 · 样本 %4 · 峰值 %5")
                                .arg(formatCurrentUa(stats.meanUa))
                                .arg(stats.chargeUc, 0, 'g', 3)
                                .arg(formatTimeS(stats.durationS))
                                .arg(stats.samples)
                                .arg(formatCurrentUa(stats.maxUa));
                } else {
                    text += QStringLiteral(" · 没有有效样本");
                }
                m_selectionLabel->setText(text);
                m_selectionLabel->setToolTip(
                    QStringLiteral("选区统计按 50 样本/桶聚合，边界为桶近似；电荷按 µA·s 积分"));
                m_selectionLabel->show();
            });
    connect(m_chart, &PowerChart::selectionCleared, m_selectionLabel, &QLabel::hide);
    m_chart->setRefreshIntervalMs(16);
    m_chart->setWindowSeconds(5.0);
}

// ---- data in -------------------------------------------------------------------

void Ppk2ToolPane::applyBatch(const application::SampleBatch &batch)
{
    if (!batch.currentUa.isEmpty() && m_envelope.latestIndex() >= 0
        && batch.startIndex < m_envelope.latestIndex() + 1) {
        m_envelope.clear(); // the measurement restarted its index space
        m_chart->clearSelection();
    }
    try {
        m_envelope.append(batch);
    } catch (const std::invalid_argument &) {
        m_envelope.clear();
        m_chart->clearSelection();
        m_envelope.append(batch);
    }
    m_chart->refresh();
}

void Ppk2ToolPane::applySnapshot(const application::ProbeSnapshot &snapshot)
{
    m_snapshot = snapshot;
    applySnapshotControls(snapshot);
}

void Ppk2ToolPane::applyStats(const application::ProbeSnapshot &snapshot)
{
    m_snapshot = snapshot;
    applyStatsValues(snapshot.stats);
    if (snapshot.capturePath.has_value()) {
        m_captureLabel->setText(QStringLiteral("已保存：%1")
                                    .arg(QFileInfo(*snapshot.capturePath).fileName()));
        m_captureLabel->setToolTip(*snapshot.capturePath);
    }
}

void Ppk2ToolPane::applySnapshotControls(const application::ProbeSnapshot &snapshot)
{
    const application::ProbeState state = snapshot.state;
    const bool connected = application::isConnected(state);
    QString badge = stateBadge(state);
    if (state == application::ProbeState::Error && snapshot.error.has_value()) {
        badge += QStringLiteral("：") + snapshot.error->message;
    }
    m_statusBadge->setText(badge);
    m_statusBadge->setToolTip(snapshot.error.has_value()
                                  ? QStringLiteral("错误类型：%1").arg(snapshot.error->kind)
                                  : QString());
    m_statusBadge->setStyleSheet(QStringLiteral("color: %1;").arg(stateColor(state)));

    QString device = QStringLiteral("未连接设备");
    if (snapshot.port.has_value()) {
        device = *snapshot.port;
        if (snapshot.identity.has_value()) {
            device += snapshot.identity->calibrated ? QStringLiteral(" · 已校准")
                                                    : QStringLiteral(" · 未校准");
        }
    }
    m_deviceLabel->setText(device);

    if (snapshot.mode.has_value()) {
        syncCombo(m_modeCombo, static_cast<int>(*snapshot.mode));
    }
    syncCombo(m_rangeCombo, snapshot.resistorRange.value_or(-1));
    if (snapshot.sourceMv.has_value()) {
        m_sourceSpin->blockSignals(true);
        m_sourceSpin->setValue(*snapshot.sourceMv);
        m_sourceSpin->blockSignals(false);
    }
    m_vddSpin->blockSignals(true);
    m_vddSpin->setValue(snapshot.vddMv);
    m_vddSpin->blockSignals(false);
    m_spikeCheckbox->blockSignals(true);
    m_spikeCheckbox->setChecked(snapshot.spikeFiltering);
    m_spikeCheckbox->blockSignals(false);
    m_dutButton->setText(snapshot.dutPower ? QStringLiteral("DUT 断电")
                                           : QStringLiteral("DUT 上电"));
    m_powerNoticeLabel->setVisible(snapshot.dutPowerMayPersist);

    for (QWidget *widget :
         {static_cast<QWidget *>(m_modeCombo), static_cast<QWidget *>(m_sourceSpin),
          static_cast<QWidget *>(m_setVoltageButton), static_cast<QWidget *>(m_dutButton),
          static_cast<QWidget *>(m_vddSpin), static_cast<QWidget *>(m_spikeCheckbox),
          static_cast<QWidget *>(m_rangeCombo)}) {
        widget->setEnabled(connected);
    }
    m_startButton->setEnabled(state == application::ProbeState::Connected);
    m_stopButton->setEnabled(state == application::ProbeState::Streaming);
    m_connectButton->setEnabled(state == application::ProbeState::Disconnected
                                || state == application::ProbeState::Error);
    m_disconnectButton->setEnabled(state != application::ProbeState::Disconnected);
    m_refreshButton->setEnabled(refreshAllowed());

    const auto calibrated = snapshot.isCalibrated();
    m_uncalLabel->setVisible(calibrated.has_value() && !*calibrated && connected);

    applyStatsValues(snapshot.stats);
    updateCaptureLabel(snapshot);
    if (snapshot.error.has_value()) {
        showError(snapshot.error->message);
    } else if (state == application::ProbeState::Error) {
        showError(QStringLiteral("设备进入错误状态"));
    }
}

void Ppk2ToolPane::applyStatsValues(const domain::PowerStats &stats)
{
    const QLocale locale(QLocale::English);
    m_samplesLabel->setText(QStringLiteral("样本 %1").arg(locale.toString(stats.nSamples)));
    m_durationLabel->setText(QStringLiteral("时长 %1 s").arg(stats.durationS, 0, 'f', 2));
    const bool measured = stats.maxUa.has_value();
    m_meanLabel->setText(measured ? QStringLiteral("均值 %1").arg(formatCurrentUa(stats.meanUa))
                                  : QStringLiteral("均值 –"));
    m_minLabel->setText(stats.minUa.has_value()
                            ? QStringLiteral("最小 %1").arg(formatCurrentUa(*stats.minUa))
                            : QStringLiteral("最小 –"));
    m_maxLabel->setText(stats.maxUa.has_value()
                            ? QStringLiteral("最大 %1").arg(formatCurrentUa(*stats.maxUa))
                            : QStringLiteral("最大 –"));
    m_chargeLabel->setText(measured
                               ? QStringLiteral("电量 %1 µC").arg(stats.chargeUc, 0, 'g', 3)
                               : QStringLiteral("电量 –"));
    m_energyLabel->setText(measured
                               ? QStringLiteral("能量 %1 µJ").arg(stats.energyUj, 0, 'g', 3)
                               : QStringLiteral("能量 –"));
    m_missedLabel->setText(QStringLiteral("丢样 %1（%2%）")
                               .arg(locale.toString(stats.missedSamples))
                               .arg(stats.missedRatio() * 100.0, 0, 'f', 1));
    if (stats.measuredRateHz > 0.0) {
        m_rateLabel->setText(
            QStringLiteral("实测采样率 %1 Sa/s").arg(stats.measuredRateHz, 0, 'f', 0));
    } else {
        m_rateLabel->setText(QStringLiteral("实测采样率 –"));
    }
}

void Ppk2ToolPane::updateCaptureLabel(const application::ProbeSnapshot &snapshot)
{
    if (snapshot.captureActive) {
        m_captureLabel->setText(QStringLiteral("落盘中：%1").arg(snapshot.captureId.value_or(QString())));
        if (snapshot.capturePath.has_value()) {
            m_captureLabel->setToolTip(*snapshot.capturePath);
        }
    } else if (snapshot.capturePath.has_value()) {
        m_captureLabel->setText(QStringLiteral("已保存：%1")
                                    .arg(QFileInfo(*snapshot.capturePath).fileName()));
        m_captureLabel->setToolTip(*snapshot.capturePath);
    } else {
        m_captureLabel->setText(QStringLiteral("落盘：开始测量后自动保存"));
        m_captureLabel->setToolTip(QStringLiteral("每次测量自动写入工作区 sessions 目录（npz）"));
    }
}

void Ppk2ToolPane::syncCombo(QComboBox *combo, int value)
{
    const int index = combo->findData(value);
    if (index >= 0) {
        combo->blockSignals(true);
        combo->setCurrentIndex(index);
        combo->blockSignals(false);
    }
}

// ---- device enumeration -----------------------------------------------------------

bool Ppk2ToolPane::refreshAllowed() const
{
    return !m_enumerating && m_snapshot.state != application::ProbeState::Connecting
        && m_snapshot.state != application::ProbeState::Streaming;
}

void Ppk2ToolPane::onRefreshClicked()
{
    if (!m_refreshConfirmed) {
        if (!m_confirmer(
                QStringLiteral("刷新设备列表"),
                QStringLiteral("刷新会打开所有“看起来是 Nordic 设备”的串口（包括 nRF52 DK "
                               "等开发板），翻转 DTR 并写入一个 0x19 字节。这个扫描不会自动连接 "
                               "PPK2。继续？"))) {
            return;
        }
        m_refreshConfirmed = true;
    }
    m_lastSelectedPort = selectedPort().value_or(QString());
    m_enumerating = true;
    m_refreshButton->setEnabled(false);
    m_deviceCombo->blockSignals(true);
    m_deviceCombo->clear();
    m_deviceCombo->addItem(QStringLiteral("枚举中…"), QVariant());
    m_deviceCombo->blockSignals(false);

    const auto api = m_api;
    const auto alive = m_alive;
    std::thread([this, api, alive] {
        QList<application::ProbeInfo> devices;
        QString failure;
        try {
            devices = api->listDevices();
        } catch (const std::exception &error) {
            failure = exceptionText(error);
        } catch (...) {
            failure = QStringLiteral("未知异常");
        }
        QMetaObject::invokeMethod(
            qApp,
            [this, alive, devices, failure] {
                if (!alive->load(std::memory_order_acquire)) {
                    return;
                }
                onDevicesReady(devices, failure);
            },
            Qt::QueuedConnection);
    }).detach();
}

void Ppk2ToolPane::onDevicesReady(const QList<application::ProbeInfo> &devices,
                                  const QString &failure)
{
    m_enumerating = false;
    m_refreshButton->setEnabled(refreshAllowed());
    const QString previous = m_lastSelectedPort;

    m_deviceCombo->blockSignals(true);
    m_deviceCombo->clear();
    if (!failure.isEmpty()) {
        m_deviceCombo->addItem(QStringLiteral("枚举失败"), QVariant());
        showError(QStringLiteral("枚举设备失败：%1").arg(failure));
    } else if (devices.isEmpty()) {
        m_deviceCombo->addItem(QStringLiteral("未找到 PPK2 设备"), QVariant());
    } else {
        for (const application::ProbeInfo &info : devices) {
            m_deviceCombo->addItem(info.displayName(), info.device);
        }
    }
    if (!previous.isEmpty()) {
        const int index = m_deviceCombo->findData(previous);
        if (index >= 0) {
            m_deviceCombo->setCurrentIndex(index);
        } else {
            m_deviceCombo->setEditText(previous);
        }
    }
    m_deviceCombo->blockSignals(false);
}

std::optional<QString> Ppk2ToolPane::selectedPort() const
{
    const int index = m_deviceCombo->currentIndex();
    const QString text = m_deviceCombo->currentText().trimmed();
    if (index >= 0 && index < m_deviceCombo->count() && text == m_deviceCombo->itemText(index)) {
        const QVariant data = m_deviceCombo->itemData(index);
        if (data.isValid() && data.canConvert<QString>()) {
            const QString port = data.toString();
            return port.isEmpty() ? std::nullopt : std::optional<QString>(port);
        }
        return std::nullopt;
    }
    return text.isEmpty() ? std::nullopt : std::optional<QString>(text);
}

// ---- connection ---------------------------------------------------------------------

void Ppk2ToolPane::onConnectClicked()
{
    const auto port = selectedPort();
    if (!port.has_value()) {
        showError(QStringLiteral("请先刷新并选择一个 PPK2 设备"));
        return;
    }
    try {
        m_api->connectPort(*port);
    } catch (const std::exception &error) {
        showError(QStringLiteral("连接失败：%1").arg(exceptionText(error)));
        return;
    }
    clearError();
}

void Ppk2ToolPane::onDisconnectClicked()
{
    bool powerOffFirst = false;
    if (dutPowered()) {
        powerOffFirst = m_confirmer(
            QStringLiteral("断开连接确认"),
            QStringLiteral("PPK2（端口 %1）正在向被测设备输出 %2 mV，断开连接不会切断这路供电。\n"
                           "是否先给被测设备断电再断开？（选「No」= 保持供电，只断开连接）")
                .arg(portForMessage())
                .arg(voltageForMessage()));
    }
    try {
        if (powerOffFirst) {
            m_api->setDutPower(false);
        }
        m_api->disconnectProbe();
    } catch (const std::exception &error) {
        showError(QStringLiteral("断开失败：%1").arg(exceptionText(error)));
        return;
    }
    clearError();
}

// ---- configuration ------------------------------------------------------------------

void Ppk2ToolPane::onModeChanged()
{
    const int value = m_modeCombo->currentData().toInt();
    if (value == 0) {
        return;
    }
    try {
        m_api->setMode(static_cast<domain::MeasurementMode>(value));
    } catch (const std::exception &error) {
        showError(QStringLiteral("设置模式失败：%1").arg(exceptionText(error)));
        if (m_snapshot.mode.has_value()) {
            syncCombo(m_modeCombo, static_cast<int>(*m_snapshot.mode));
        }
        return;
    }
    clearError();
}

void Ppk2ToolPane::onSetVoltageClicked()
{
    const int millivolts = m_sourceSpin->value();
    try {
        if (dutPowered()) {
            const bool confirmed = m_confirmer(
                QStringLiteral("修改输出电压确认"),
                QStringLiteral("PPK2（端口 %1）正在向被测设备供电，即将把输出电压改为 %2 mV。确认？")
                    .arg(portForMessage())
                    .arg(millivolts));
            if (!confirmed) {
                return;
            }
            m_api->setSourceVoltage(millivolts, true);
        } else {
            m_api->setSourceVoltage(millivolts);
        }
    } catch (const std::exception &error) {
        showError(QStringLiteral("设置电压失败：%1").arg(exceptionText(error)));
        return;
    }
    clearError();
}

void Ppk2ToolPane::onDutPowerClicked()
{
    try {
        if (!dutPowered()) {
            const int millivolts = voltageForMessage();
            const bool confirmed = m_confirmer(
                QStringLiteral("DUT 上电确认"),
                QStringLiteral("即将通过 PPK2（端口 %1）向被测设备输出 %2 mV 供电。确认？")
                    .arg(portForMessage())
                    .arg(millivolts));
            if (!confirmed) {
                return;
            }
            m_api->setDutPower(true, true);
        } else {
            m_api->setDutPower(false); // powering off needs no confirmation
        }
    } catch (const std::exception &error) {
        showError(QStringLiteral("DUT 供电操作失败：%1").arg(exceptionText(error)));
        return;
    }
    clearError();
}

void Ppk2ToolPane::onVddChanged(int millivolts)
{
    try {
        m_api->setVdd(millivolts);
    } catch (const std::exception &error) {
        showError(QStringLiteral("设置 VDD 失败：%1").arg(exceptionText(error)));
        m_vddSpin->blockSignals(true);
        m_vddSpin->setValue(m_snapshot.vddMv);
        m_vddSpin->blockSignals(false);
        return;
    }
    clearError();
}

void Ppk2ToolPane::onSpikeToggled(bool on)
{
    try {
        m_api->setSpikeFiltering(on);
    } catch (const std::exception &error) {
        showError(QStringLiteral("设置尖峰滤波失败：%1").arg(exceptionText(error)));
        m_spikeCheckbox->blockSignals(true);
        m_spikeCheckbox->setChecked(!on);
        m_spikeCheckbox->blockSignals(false);
        return;
    }
    clearError();
}

void Ppk2ToolPane::onRangeChanged()
{
    const int value = m_rangeCombo->currentData().toInt();
    try {
        m_api->setResistorRange(value < 0 ? std::nullopt : std::optional<int>(value));
    } catch (const std::exception &error) {
        showError(QStringLiteral("设置量程失败：%1").arg(exceptionText(error)));
        syncCombo(m_rangeCombo, m_snapshot.resistorRange.value_or(-1));
        return;
    }
    clearError();
}

// ---- measurement ---------------------------------------------------------------------

void Ppk2ToolPane::onStartClicked()
{
    try {
        m_api->startMeasurement();
    } catch (const std::exception &error) {
        showError(QStringLiteral("开始测量失败：%1").arg(exceptionText(error)));
        return;
    }
    clearError();
    m_noticeLabel->hide();
}

void Ppk2ToolPane::onStopClicked()
{
    try {
        m_api->stopMeasurement();
    } catch (const std::exception &error) {
        showError(QStringLiteral("停止测量失败：%1").arg(exceptionText(error)));
        return;
    }
    clearError();
}

void Ppk2ToolPane::onWindowChanged()
{
    const double value = m_windowCombo->currentData().toDouble();
    m_chart->setWindowSeconds(value < 0 ? std::nullopt : std::optional<double>(value));
}

// ---- display-only --------------------------------------------------------------------

void Ppk2ToolPane::showOverflow(int dropped)
{
    try {
        const application::ProbeSnapshot current = m_api->snapshot();
        applySnapshot(current);
        applyStats(current);
    } catch (const std::exception &) {
        // the pane still reports the dropped events below
    }
    m_noticeLabel->setText(
        QStringLiteral("⚠ 显示跟不上，已丢弃 %1 条显示事件；测量与落盘不受影响").arg(dropped));
    m_noticeLabel->show();
}

// ---- helpers --------------------------------------------------------------------------

bool Ppk2ToolPane::dutPowered() const
{
    return m_snapshot.dutPower;
}

QString Ppk2ToolPane::portForMessage() const
{
    if (m_snapshot.port.has_value() && !m_snapshot.port->isEmpty()) {
        return *m_snapshot.port;
    }
    return selectedPort().value_or(QStringLiteral("未知端口"));
}

int Ppk2ToolPane::voltageForMessage() const
{
    if (m_snapshot.sourceMv.has_value()) {
        return *m_snapshot.sourceMv;
    }
    return m_sourceSpin->value();
}

void Ppk2ToolPane::showError(const QString &message)
{
    m_errorLabel->setText(QStringLiteral("⚠ %1").arg(message));
    m_errorLabel->show();
}

void Ppk2ToolPane::clearError()
{
    m_errorLabel->hide();
}

QString Ppk2ToolPane::errorText() const
{
    return m_errorLabel->text();
}

bool Ppk2ToolPane::errorVisible() const
{
    return !m_errorLabel->isHidden();
}

application::ProbeSnapshot makeDisconnectedSnapshot()
{
    application::ProbeSnapshot snapshot;
    snapshot.revision = 0;
    snapshot.state = application::ProbeState::Disconnected;
    return snapshot;
}

} // namespace egt::ppk2::presentation
