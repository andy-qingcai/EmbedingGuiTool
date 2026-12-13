#include "tools/blebridge/presentation/BleBridgePane.h"

#include "core/Settings.h"
#include "tools/blebridge/application/BleBridgeMessages.h"
#include "tools/blebridge/domain/Protocol.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSpinBox>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

namespace egt::blebridge {
namespace {

const QString kErrorColor = QStringLiteral("#cf222e");
const QString kNoticeColor = QStringLiteral("#1f6feb");
const QString kMutedColor = QStringLiteral("#6e7781");
const QString kOkColor = QStringLiteral("#1a7f37");

QString formatTime(qint64 wallClockMs)
{
    return QDateTime::fromMSecsSinceEpoch(wallClockMs).toString(QStringLiteral("HH:mm:ss.zzz"));
}

QString notificationKindText(quint8 subtype)
{
    return subtype == 0x01 ? QStringLiteral("外设写入") : QStringLiteral("通知");
}

void setupTable(QTableWidget *table)
{
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->setWordWrap(false);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
}

} // namespace

QString addressTypeText(quint8 addrType)
{
    return addrType == 1 ? QStringLiteral("随机") : QStringLiteral("公有");
}

QString advTypeText(quint8 advType)
{
    switch (advType) {
    case 0:
        return QStringLiteral("可连接");
    case 2:
        return QStringLiteral("可扫描");
    case 3:
        return QStringLiteral("不可连接");
    case 4:
        return QStringLiteral("扫描响应");
    default:
        return QStringLiteral("类型 %1").arg(advType);
    }
}

QString serviceUuidText(const QVector<quint16> &uuids)
{
    QStringList parts;
    const int shown = std::min(int(uuids.size()), 3);
    for (int index = 0; index < shown; ++index) {
        parts.append(proto::formatUuid16(uuids.at(index)));
    }
    if (uuids.size() > shown) {
        parts.append(QStringLiteral("…"));
    }
    return parts.join(QLatin1Char(' '));
}

BleBridgePane::BleBridgePane(BleBridgeApi *api, Settings *settings, QWidget *parent)
    : QWidget(parent), m_api(api), m_settings(settings)
{
    buildUi();
    if (m_settings != nullptr) {
        m_addressEdit->setText(m_settings->stringValue(QStringLiteral("blebridge/address")));
        m_uuidEdit->setText(
            m_settings->stringValue(QStringLiteral("blebridge/uuid16"), QStringLiteral("2A37")));
        m_serviceUuidEdit->setText(
            m_settings->stringValue(QStringLiteral("blebridge/serviceUuid16")));
        m_scanDurationSpin->setValue(
            m_settings->intValue(QStringLiteral("blebridge/scanDurationMs"), 8000));
    }
    refreshSessions(m_settings != nullptr
                        ? m_settings->stringValue(QStringLiteral("blebridge/sessionId"))
                        : QString());
    if (m_api != nullptr) {
        m_snapshot = m_api->snapshot();
        if (m_snapshot != nullptr) {
            applySnapshotToWidgets(*m_snapshot);
        }
    }
    showMessage(QStringLiteral("选择串口会话后点「接入」；也可点「打开 921600…」由本工具打开会话"),
                false);
}

void BleBridgePane::buildUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // ---- serial session bar -------------------------------------------------
    m_sessionCombo = new QComboBox(this);
    m_sessionCombo->setMinimumWidth(280);
    m_refreshButton = new QPushButton(QStringLiteral("刷新"), this);
    m_refreshButton->setToolTip(QStringLiteral("重新列出串口工具里已打开的会话"));
    m_attachButton = new QPushButton(QStringLiteral("接入"), this);
    m_attachButton->setToolTip(QStringLiteral("监听该会话上的桥协议；不重新打开端口"));
    m_detachButton = new QPushButton(QStringLiteral("断开"), this);
    m_detachButton->setToolTip(QStringLiteral("停止监听，串口会话保持打开"));
    m_openButton = new QPushButton(QStringLiteral("打开 921600…（会翻转 DTR/RTS）"), this);
    m_openButton->setToolTip(
        QStringLiteral("以 921600 8N1 打开新串口会话并接入；打开端口会翻转 DTR/RTS，可能复位目标板"));
    m_closeOwnedButton = new QPushButton(QStringLiteral("关闭本工具打开的会话"), this);
    m_closeOwnedButton->setToolTip(QStringLiteral("只关闭本工具打开的会话，旁听的会话不动"));
    m_sourceLabel = new QLabel(this);
    m_sourceLabel->setStyleSheet(QStringLiteral("color: %1").arg(kMutedColor));

    auto *sourceRow = new QHBoxLayout();
    sourceRow->addWidget(new QLabel(QStringLiteral("串口会话"), this));
    sourceRow->addWidget(m_sessionCombo, 1);
    sourceRow->addWidget(m_refreshButton);
    sourceRow->addWidget(m_attachButton);
    sourceRow->addWidget(m_detachButton);
    sourceRow->addWidget(m_openButton);
    sourceRow->addWidget(m_closeOwnedButton);
    sourceRow->addWidget(m_sourceLabel, 1);
    root->addLayout(sourceRow);

    // ---- bridge bar ---------------------------------------------------------
    m_linkLabel = new QLabel(QStringLiteral("未接入"), this);
    m_pingButton = new QPushButton(QStringLiteral("Ping"), this);
    m_infoButton = new QPushButton(QStringLiteral("桥信息"), this);
    m_infoButton->setToolTip(QStringLiteral("发送 info（0x02），响应 JSON 显示在「桥信息」页"));
    m_resetButton = new QPushButton(QStringLiteral("复位桥…"), this);
    m_resetButton->setToolTip(QStringLiteral("发送 reset（0x0D）：固件断开 BLE 并软复位"));
    auto *bridgeRow = new QHBoxLayout();
    bridgeRow->addWidget(new QLabel(QStringLiteral("桥状态"), this));
    bridgeRow->addWidget(m_linkLabel, 1);
    bridgeRow->addWidget(m_pingButton);
    bridgeRow->addWidget(m_infoButton);
    bridgeRow->addWidget(m_resetButton);
    root->addLayout(bridgeRow);

    // ---- scan ---------------------------------------------------------------
    m_scanDurationSpin = new QSpinBox(this);
    m_scanDurationSpin->setRange(0, 60000);
    m_scanDurationSpin->setSingleStep(1000);
    m_scanDurationSpin->setValue(8000);
    m_scanDurationSpin->setSuffix(QStringLiteral(" ms"));
    m_scanDurationSpin->setSpecialValueText(QStringLiteral("固件默认"));
    m_scanStartButton = new QPushButton(QStringLiteral("开始扫描"), this);
    m_scanStopButton = new QPushButton(QStringLiteral("停止扫描"), this);
    m_scanLabel = new QLabel(QStringLiteral("空闲"), this);
    m_scanLabel->setStyleSheet(QStringLiteral("color: %1").arg(kMutedColor));
    auto *scanRow = new QHBoxLayout();
    scanRow->addWidget(new QLabel(QStringLiteral("扫描"), this));
    scanRow->addWidget(m_scanDurationSpin);
    scanRow->addWidget(m_scanStartButton);
    scanRow->addWidget(m_scanStopButton);
    scanRow->addWidget(m_scanLabel, 1);
    root->addLayout(scanRow);

    m_deviceTable = new QTableWidget(0, 6, this);
    m_deviceTable->setHorizontalHeaderLabels({QStringLiteral("地址"), QStringLiteral("名称"),
                                              QStringLiteral("RSSI"), QStringLiteral("广播类型"),
                                              QStringLiteral("服务 UUID"), QStringLiteral("次数")});
    setupTable(m_deviceTable);
    m_deviceTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_deviceTable->setMinimumHeight(120);
    m_deviceTable->setToolTip(QStringLiteral("双击一行可把地址填入下方的连接栏"));
    root->addWidget(m_deviceTable, 2);

    // ---- connect ------------------------------------------------------------
    m_addressEdit = new QLineEdit(this);
    m_addressEdit->setPlaceholderText(QStringLiteral("AA:BB:CC:DD:EE:FF"));
    m_addressEdit->setMaximumWidth(220);
    m_randomCheck = new QCheckBox(QStringLiteral("随机地址"), this);
    m_connectButton = new QPushButton(QStringLiteral("按地址连接"), this);
    m_nameEdit = new QLineEdit(this);
    m_nameEdit->setPlaceholderText(QStringLiteral("广播名"));
    m_nameEdit->setMaximumWidth(180);
    m_connectNameButton = new QPushButton(QStringLiteral("按名称连接"), this);
    m_disconnectButton = new QPushButton(QStringLiteral("断开 BLE"), this);
    m_connectionLabel = new QLabel(QStringLiteral("未连接"), this);
    m_connectionLabel->setStyleSheet(QStringLiteral("color: %1").arg(kMutedColor));
    auto *connectRow = new QHBoxLayout();
    connectRow->addWidget(new QLabel(QStringLiteral("连接"), this));
    connectRow->addWidget(m_addressEdit);
    connectRow->addWidget(m_randomCheck);
    connectRow->addWidget(m_connectButton);
    connectRow->addWidget(m_nameEdit);
    connectRow->addWidget(m_connectNameButton);
    connectRow->addWidget(m_disconnectButton);
    connectRow->addWidget(m_connectionLabel, 1);
    root->addLayout(connectRow);

    // ---- GATT ---------------------------------------------------------------
    m_uuidEdit = new QLineEdit(this);
    m_uuidEdit->setPlaceholderText(QStringLiteral("2A37"));
    m_uuidEdit->setMaximumWidth(100);
    m_readButton = new QPushButton(QStringLiteral("读"), this);
    m_subscribeButton = new QPushButton(QStringLiteral("订阅"), this);
    m_unsubscribeButton = new QPushButton(QStringLiteral("取消订阅"), this);
    m_serviceUuidEdit = new QLineEdit(this);
    m_serviceUuidEdit->setPlaceholderText(QStringLiteral("0x0000（重发现）"));
    m_serviceUuidEdit->setMaximumWidth(140);
    m_discoverButton = new QPushButton(QStringLiteral("发现服务"), this);
    auto *gattRow = new QHBoxLayout();
    gattRow->addWidget(new QLabel(QStringLiteral("GATT UUID"), this));
    gattRow->addWidget(m_uuidEdit);
    gattRow->addWidget(m_readButton);
    gattRow->addWidget(m_subscribeButton);
    gattRow->addWidget(m_unsubscribeButton);
    gattRow->addWidget(new QLabel(QStringLiteral("服务 UUID"), this));
    gattRow->addWidget(m_serviceUuidEdit);
    gattRow->addWidget(m_discoverButton);
    gattRow->addStretch(1);
    root->addLayout(gattRow);

    m_valueEdit = new QLineEdit(this);
    m_valueEdit->setPlaceholderText(QStringLiteral("写入值（十六进制，如 01 A0 FF）"));
    m_withResponseCheck = new QCheckBox(QStringLiteral("带响应"), this);
    m_withResponseCheck->setChecked(true);
    m_writeButton = new QPushButton(QStringLiteral("写入"), this);
    m_responseLabel = new QLabel(QStringLiteral("—"), this);
    m_responseLabel->setWordWrap(true);
    m_responseLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *writeRow = new QHBoxLayout();
    writeRow->addWidget(new QLabel(QStringLiteral("写入值"), this));
    writeRow->addWidget(m_valueEdit, 1);
    writeRow->addWidget(m_withResponseCheck);
    writeRow->addWidget(m_writeButton);
    writeRow->addWidget(new QLabel(QStringLiteral("最近响应"), this));
    writeRow->addWidget(m_responseLabel, 2);
    root->addLayout(writeRow);

    // ---- logs ---------------------------------------------------------------
    m_tabs = new QTabWidget(this);
    m_notificationTable = new QTableWidget(0, 6, m_tabs);
    m_notificationTable->setHorizontalHeaderLabels(
        {QStringLiteral("时间"), QStringLiteral("类型"), QStringLiteral("UUID"),
         QStringLiteral("Handle"), QStringLiteral("长度"), QStringLiteral("数据（HEX）")});
    setupTable(m_notificationTable);
    m_notificationTable->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    m_eventTable = new QTableWidget(0, 3, m_tabs);
    m_eventTable->setHorizontalHeaderLabels(
        {QStringLiteral("时间"), QStringLiteral("类型"), QStringLiteral("详情")});
    setupTable(m_eventTable);
    m_eventTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_infoView = new QPlainTextEdit(m_tabs);
    m_infoView->setReadOnly(true);
    m_infoView->setPlaceholderText(QStringLiteral("点「桥信息」读取固件 info JSON"));
    m_tabs->addTab(m_notificationTable, QStringLiteral("通知"));
    m_tabs->addTab(m_eventTable, QStringLiteral("事件"));
    m_tabs->addTab(m_infoView, QStringLiteral("桥信息"));
    root->addWidget(m_tabs, 2);

    m_countersLabel = new QLabel(this);
    m_countersLabel->setStyleSheet(QStringLiteral("color: %1").arg(kMutedColor));
    m_countersLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_messageLabel = new QLabel(this);
    m_messageLabel->setWordWrap(true);
    m_errorLabel = new QLabel(this);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setStyleSheet(QStringLiteral("color: %1").arg(kErrorColor));
    m_errorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(m_countersLabel);
    root->addWidget(m_messageLabel);
    root->addWidget(m_errorLabel);

    connect(m_refreshButton, &QPushButton::clicked, this, [this]() {
        refreshSessions();
        showMessage(QStringLiteral("已刷新串口会话列表"), false);
    });
    connect(m_attachButton, &QPushButton::clicked, this, [this]() { doAttach(); });
    connect(m_detachButton, &QPushButton::clicked, this, [this]() { doDetach(); });
    connect(m_openButton, &QPushButton::clicked, this, [this]() { doOpenSession(); });
    connect(m_closeOwnedButton, &QPushButton::clicked, this,
            [this]() { doCloseOwnedSession(); });
    connect(m_pingButton, &QPushButton::clicked, this, [this]() { doPing(); });
    connect(m_infoButton, &QPushButton::clicked, this, [this]() { doInfo(); });
    connect(m_resetButton, &QPushButton::clicked, this, [this]() { doReset(); });
    connect(m_scanStartButton, &QPushButton::clicked, this, [this]() { doScanStart(); });
    connect(m_scanStopButton, &QPushButton::clicked, this, [this]() { doScanStop(); });
    connect(m_connectButton, &QPushButton::clicked, this, [this]() { doConnectAddress(); });
    connect(m_connectNameButton, &QPushButton::clicked, this, [this]() { doConnectName(); });
    connect(m_disconnectButton, &QPushButton::clicked, this, [this]() { doDisconnect(); });
    connect(m_readButton, &QPushButton::clicked, this, [this]() { doGattRead(); });
    connect(m_writeButton, &QPushButton::clicked, this, [this]() { doGattWrite(); });
    connect(m_subscribeButton, &QPushButton::clicked, this, [this]() { doSubscribe(); });
    connect(m_unsubscribeButton, &QPushButton::clicked, this, [this]() { doUnsubscribe(); });
    connect(m_discoverButton, &QPushButton::clicked, this,
            [this]() { doDiscoverServices(); });
    connect(m_deviceTable, &QTableWidget::cellDoubleClicked, this,
            [this](int row, int) { fillAddressFromDevice(row); });
}

QString BleBridgePane::messageText() const
{
    return m_messageLabel != nullptr ? m_messageLabel->text() : QString();
}

void BleBridgePane::showMessage(const QString &text, bool error)
{
    if (m_messageLabel == nullptr) {
        return;
    }
    m_messageLabel->setText(text);
    m_messageLabel->setToolTip(text);
    m_messageLabel->setStyleSheet(
        QStringLiteral("color: %1").arg(error ? kErrorColor : kNoticeColor));
}

QString BleBridgePane::currentSessionId() const
{
    if (m_sessionCombo == nullptr) {
        return {};
    }
    return m_sessionCombo->currentData().toString();
}

QString BleBridgePane::currentSessionEndpoint() const
{
    if (m_sessionCombo == nullptr) {
        return {};
    }
    return m_sessionCombo->currentData(Qt::UserRole + 1).toString();
}

void BleBridgePane::rememberSession(const QString &sessionId, const QString &endpoint)
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("blebridge/sessionId"), sessionId);
    m_settings->setValue(QStringLiteral("blebridge/endpoint"), endpoint);
}

void BleBridgePane::refreshSessions(const QString &preferredSessionId)
{
    if (m_sessionCombo == nullptr) {
        return;
    }
    QString wanted = preferredSessionId;
    if (wanted.isEmpty()) {
        wanted = m_sessionCombo->currentData().toString();
    }
    if (wanted.isEmpty() && m_settings != nullptr) {
        wanted = m_settings->stringValue(QStringLiteral("blebridge/sessionId"));
    }

    m_sessionCombo->clear();
    QList<BridgeSession> sessions;
    if (m_api != nullptr) {
        sessions = m_api->sessions();
    }
    int selected = -1;
    for (const BridgeSession &session : sessions) {
        QString label = QStringLiteral("%1 · %2").arg(session.endpoint, session.id);
        if (session.baudRate > 0) {
            label += QStringLiteral(" · %1 bps").arg(session.baudRate);
        }
        m_sessionCombo->addItem(label, session.id);
        const int row = m_sessionCombo->count() - 1;
        m_sessionCombo->setItemData(row, session.endpoint, Qt::UserRole + 1);
        m_sessionCombo->setItemData(row, session.error, Qt::ToolTipRole);
        if (session.id == wanted) {
            selected = row;
        }
    }
    if (sessions.isEmpty()) {
        m_sessionCombo->addItem(QStringLiteral("（没有已打开的串口会话）"), QString());
        m_sessionCombo->setEnabled(false);
    } else {
        m_sessionCombo->setEnabled(true);
        if (selected < 0) {
            selected = 0;
        }
        m_sessionCombo->setCurrentIndex(selected);
    }

    if (m_api == nullptr || !m_api->transportAvailable()) {
        m_sourceLabel->setText(QStringLiteral("串口服务不可用"));
    } else if (sessions.isEmpty()) {
        m_sourceLabel->setText(
            QStringLiteral("没有已打开的会话：可在串口工具里打开，或点「打开 921600…」"));
    } else {
        m_sourceLabel->setText(QStringLiteral("已打开 %1 个会话").arg(sessions.size()));
    }

    const BleBridgeSnapshot fallback;
    updateEnabledState(m_snapshot != nullptr ? *m_snapshot : fallback);
}

void BleBridgePane::doAttach()
{
    if (m_api == nullptr) {
        showMessage(QStringLiteral("没有桥服务"), true);
        return;
    }
    const QString sessionId = currentSessionId();
    if (sessionId.isEmpty()) {
        showMessage(messages::sessionRequired(), true);
        return;
    }
    QString error;
    if (!m_api->attachSession(sessionId, &error)) {
        showMessage(error.isEmpty() ? QStringLiteral("接入失败") : error, true);
        return;
    }
    rememberSession(sessionId, currentSessionEndpoint());
    showMessage(QStringLiteral("已接入会话 %1").arg(sessionId), false);
}

void BleBridgePane::doDetach()
{
    if (m_api != nullptr) {
        m_api->detachSession();
    }
    showMessage(QStringLiteral("已停止监听（串口会话保持打开）"), false);
}

void BleBridgePane::doOpenSession()
{
    if (m_api == nullptr) {
        showMessage(QStringLiteral("没有桥服务"), true);
        return;
    }
    QString hint;
    if (m_settings != nullptr) {
        hint = m_settings->stringValue(QStringLiteral("blebridge/endpoint"));
    }
    bool ok = false;
    const QString endpoint = QInputDialog::getText(
        this, QStringLiteral("打开串口（921600，8N1）"),
        QStringLiteral("串口端口路径。\n注意：打开端口会翻转 DTR/RTS，可能复位目标板。"),
        QLineEdit::Normal, hint, &ok);
    if (!ok) {
        return;
    }
    if (endpoint.trimmed().isEmpty()) {
        showMessage(messages::openEndpointRequired(), true);
        return;
    }
    QString error;
    const QString sessionId = m_api->openSessionAtDefaultBaud(endpoint, &error);
    if (sessionId.isEmpty()) {
        showMessage(error.isEmpty() ? messages::openFailed(endpoint) : error, true);
        return;
    }
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/endpoint"), endpoint.trimmed());
    }
    refreshSessions(sessionId);
    rememberSession(sessionId, endpoint.trimmed());
    showMessage(QStringLiteral("已打开并接入 %1（921600）").arg(endpoint.trimmed()), false);
}

void BleBridgePane::doCloseOwnedSession()
{
    if (m_api == nullptr) {
        return;
    }
    m_api->closeOwnedSession();
    refreshSessions();
    showMessage(QStringLiteral("已关闭本工具打开的串口会话"), false);
}

void BleBridgePane::doPing()
{
    if (m_api == nullptr) {
        return;
    }
    QString error;
    if (!m_api->ping(&error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已发送 ping，等待响应"), false);
}

void BleBridgePane::doInfo()
{
    if (m_api == nullptr) {
        return;
    }
    QString error;
    if (!m_api->info(&error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已请求桥信息"), false);
}

void BleBridgePane::doScanStart()
{
    if (m_api == nullptr) {
        return;
    }
    const int duration = m_scanDurationSpin->value();
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/scanDurationMs"), duration);
    }
    QString error;
    if (!m_api->scanStart(static_cast<quint16>(duration), &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(duration == 0 ? QStringLiteral("已开始扫描（固件默认时长）")
                              : QStringLiteral("已开始扫描（%1 ms）").arg(duration),
                false);
}

void BleBridgePane::doScanStop()
{
    if (m_api == nullptr) {
        return;
    }
    QString error;
    if (!m_api->scanStop(&error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已请求停止扫描"), false);
}

void BleBridgePane::doConnectAddress()
{
    if (m_api == nullptr) {
        return;
    }
    const QString address = m_addressEdit->text().trimmed();
    if (address.isEmpty()) {
        showMessage(QStringLiteral("请先填写地址，或在扫描表里双击一行"), true);
        return;
    }
    bool ok = false;
    const QByteArray bytes = proto::parseAddress(address, &ok);
    if (!ok) {
        showMessage(messages::badAddress(address), true);
        return;
    }
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/address"), address);
    }
    QString error;
    if (!m_api->connectAddress(address, m_randomCheck->isChecked(), &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已发起连接：%1（%2地址）")
                    .arg(proto::formatAddress(bytes))
                    .arg(m_randomCheck->isChecked() ? QStringLiteral("随机") : QStringLiteral("公有")),
                false);
}

void BleBridgePane::doConnectName()
{
    if (m_api == nullptr) {
        return;
    }
    const QString name = m_nameEdit->text().trimmed();
    if (name.isEmpty()) {
        showMessage(messages::connectNameRequired(), true);
        return;
    }
    QString error;
    if (!m_api->connectName(name, &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已发起按名称连接：%1").arg(name), false);
}

void BleBridgePane::doDisconnect()
{
    if (m_api == nullptr) {
        return;
    }
    QString error;
    if (!m_api->disconnect(&error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已发送断开连接"), false);
}

bool BleBridgePane::parseUuidField(QLineEdit *edit, const QString &fieldName, quint16 *uuid)
{
    if (proto::parseUuid16(edit->text(), uuid)) {
        return true;
    }
    showMessage(QStringLiteral("%1 不是有效的 16 位 UUID：%2（示例 2A37 或 0x2A37）")
                    .arg(fieldName, edit->text().trimmed()),
                true);
    edit->setFocus();
    return false;
}

void BleBridgePane::doGattRead()
{
    if (m_api == nullptr) {
        return;
    }
    quint16 uuid = 0;
    if (!parseUuidField(m_uuidEdit, QStringLiteral("GATT UUID"), &uuid)) {
        return;
    }
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/uuid16"), m_uuidEdit->text().trimmed());
    }
    QString error;
    if (!m_api->gattRead(uuid, &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已发送读请求：%1").arg(proto::formatUuid16(uuid)), false);
}

void BleBridgePane::doGattWrite()
{
    if (m_api == nullptr) {
        return;
    }
    quint16 uuid = 0;
    if (!parseUuidField(m_uuidEdit, QStringLiteral("GATT UUID"), &uuid)) {
        return;
    }
    QByteArray value;
    if (!proto::parseHexBytes(m_valueEdit->text(), &value)) {
        showMessage(QStringLiteral("写入值需要成对的十六进制字节（如 01 A0 FF）"), true);
        m_valueEdit->setFocus();
        return;
    }
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/uuid16"), m_uuidEdit->text().trimmed());
    }
    QString error;
    if (!m_api->gattWrite(uuid, value, m_withResponseCheck->isChecked(), &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已发送写请求：%1，%2 字节")
                    .arg(proto::formatUuid16(uuid))
                    .arg(value.size()),
                false);
}

void BleBridgePane::doSubscribe()
{
    if (m_api == nullptr) {
        return;
    }
    quint16 uuid = 0;
    if (!parseUuidField(m_uuidEdit, QStringLiteral("GATT UUID"), &uuid)) {
        return;
    }
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/uuid16"), m_uuidEdit->text().trimmed());
    }
    QString error;
    if (!m_api->subscribe(uuid, &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已订阅：%1").arg(proto::formatUuid16(uuid)), false);
}

void BleBridgePane::doUnsubscribe()
{
    if (m_api == nullptr) {
        return;
    }
    quint16 uuid = 0;
    if (!parseUuidField(m_uuidEdit, QStringLiteral("GATT UUID"), &uuid)) {
        return;
    }
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/uuid16"), m_uuidEdit->text().trimmed());
    }
    QString error;
    if (!m_api->unsubscribe(uuid, &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已取消订阅：%1").arg(proto::formatUuid16(uuid)), false);
}

void BleBridgePane::doDiscoverServices()
{
    if (m_api == nullptr) {
        return;
    }
    const QString text = m_serviceUuidEdit->text().trimmed();
    quint16 serviceUuid = 0;
    if (!text.isEmpty() && !proto::parseUuid16(text, &serviceUuid)) {
        showMessage(QStringLiteral("服务 UUID 不是有效的十六进制：%1（留空或 0 表示重发现）")
                        .arg(text),
                    true);
        m_serviceUuidEdit->setFocus();
        return;
    }
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("blebridge/serviceUuid16"), text);
    }
    QString error;
    if (!m_api->discoverServices(serviceUuid, &error)) {
        showMessage(error, true);
        return;
    }
    showMessage(serviceUuid == 0 ? QStringLiteral("已请求重发现上一个服务")
                                 : QStringLiteral("已请求发现服务 %1")
                                       .arg(proto::formatUuid16(serviceUuid)),
                false);
}

void BleBridgePane::doReset()
{
    if (m_api == nullptr) {
        return;
    }
    const auto answer = QMessageBox::question(
        this, QStringLiteral("复位桥"),
        QStringLiteral("将发送 reset（0x0D）：固件会先尽力断开 BLE 链路，再软复位。\n确定要复位吗？"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (!m_api->reset(&error)) {
        showMessage(error, true);
        return;
    }
    showMessage(QStringLiteral("已发送复位请求"), false);
}

void BleBridgePane::fillAddressFromDevice(int row)
{
    QTableWidgetItem *address = m_deviceTable->item(row, 0);
    if (address == nullptr) {
        return;
    }
    m_addressEdit->setText(address->text());
    m_randomCheck->setChecked(address->data(Qt::UserRole).toInt() == 1);
    showMessage(QStringLiteral("已填入地址 %1").arg(address->text()), false);
}

void BleBridgePane::applySnapshot(const BleBridgeSnapshotPtr &snapshot)
{
    if (snapshot == nullptr) {
        return;
    }
    m_snapshot = snapshot;
    applySnapshotToWidgets(*snapshot);
}

void BleBridgePane::applySnapshotToWidgets(const BleBridgeSnapshot &snapshot)
{
    QString linkText;
    QString linkColor = kMutedColor;
    switch (snapshot.link) {
    case BridgeLinkState::Detached:
        linkText = QStringLiteral("未接入");
        break;
    case BridgeLinkState::Attached:
        linkText = QStringLiteral("已接入 %1（会话 %2）")
                       .arg(snapshot.endpoint.isEmpty() ? QStringLiteral("串口") : snapshot.endpoint,
                            snapshot.sessionId);
        linkColor = kOkColor;
        break;
    case BridgeLinkState::Failed:
        linkText = QStringLiteral("已断开：%1")
                       .arg(snapshot.error.isEmpty() ? QStringLiteral("会话不可用") : snapshot.error);
        linkColor = kErrorColor;
        break;
    }
    m_linkLabel->setText(linkText);
    m_linkLabel->setToolTip(linkText);
    m_linkLabel->setStyleSheet(QStringLiteral("color: %1").arg(linkColor));

    if (snapshot.connection.connected) {
        QString text = QStringLiteral("已连接 %1（%2，%3）")
                           .arg(snapshot.connection.address,
                                snapshot.connection.role == proto::kRolePeripheral
                                    ? QStringLiteral("外设")
                                    : QStringLiteral("中心"),
                                snapshot.connection.addrType == 1
                                    ? QStringLiteral("随机地址")
                                    : QStringLiteral("公有地址"));
        if (!snapshot.connection.peerName.isEmpty()) {
            text += QStringLiteral(" · %1").arg(snapshot.connection.peerName);
        }
        text += snapshot.connection.mtu > 0
            ? QStringLiteral(" · MTU %1").arg(snapshot.connection.mtu)
            : QStringLiteral(" · MTU 未协商");
        m_connectionLabel->setText(text);
        m_connectionLabel->setStyleSheet(QStringLiteral("color: %1").arg(kOkColor));
    } else {
        m_connectionLabel->setText(QStringLiteral("未连接"));
        m_connectionLabel->setStyleSheet(QStringLiteral("color: %1").arg(kMutedColor));
    }

    m_scanLabel->setText(snapshot.scanning
                             ? QStringLiteral("扫描中（%1 台设备）").arg(snapshot.devices.size())
                             : QStringLiteral("空闲（%1 台设备）").arg(snapshot.devices.size()));

    m_responseLabel->setText(snapshot.hasResponse ? snapshot.lastResponseText : QStringLiteral("—"));
    m_responseLabel->setStyleSheet(
        QStringLiteral("color: %1")
            .arg(!snapshot.hasResponse ? kMutedColor
                                       : (snapshot.lastStatus == proto::kStatusOk ? kOkColor
                                                                                  : kErrorColor)));

    const BridgeCounters &counters = snapshot.counters;
    m_countersLabel->setText(
        QStringLiteral("帧 %1 · CRC 错 %2 · 重同步 %3 · 丢字节 %4 · 事件 %5 · 通知 %6 · "
                       "请求 %7 · 成功 %8 · 失败 %9 · 超时 %10 · 孤立响应 %11 · 待响应 %12 · "
                       "收队列 %13 · 发队列 %14")
            .arg(counters.framesOk)
            .arg(counters.crcErrors)
            .arg(counters.resyncs)
            .arg(counters.bytesDropped)
            .arg(counters.events)
            .arg(counters.notifications)
            .arg(counters.requestsSent)
            .arg(counters.responsesOk)
            .arg(counters.responsesError)
            .arg(counters.requestTimeouts)
            .arg(counters.orphanResponses)
            .arg(snapshot.pendingRequests)
            .arg(snapshot.queuedChunks)
            .arg(snapshot.outboundPending));
    m_countersLabel->setToolTip(
        QStringLiteral("传输丢弃字节 %1 · 扫描设备丢弃 %2 · 通知丢弃 %3 · 拒绝请求 %4 · "
                       "事件序号跳变 %5 · 畸形事件 %6 · 畸形帧 %7 · 未支持事件 %8")
            .arg(counters.transportDroppedBytes)
            .arg(counters.scanDevicesDropped)
            .arg(counters.notificationsDropped)
            .arg(counters.rejectedRequests)
            .arg(counters.eventSeqGaps)
            .arg(counters.malformedEvents)
            .arg(counters.malformedFrames)
            .arg(counters.unsupportedEvents));

    m_errorLabel->setText(snapshot.error);
    m_errorLabel->setVisible(!snapshot.error.isEmpty());

    if (snapshot.hasInfo) {
        if (snapshot.infoJson != m_lastInfoText) {
            m_lastInfoText = snapshot.infoJson;
            m_infoView->setPlainText(snapshot.infoJson);
        }
    } else if (!m_lastInfoText.isEmpty()) {
        m_lastInfoText.clear();
        m_infoView->clear();
    }

    syncDeviceTable(snapshot.devices);
    syncEventTable(snapshot.events);
    syncNotificationTable(snapshot.notifications);
    updateEnabledState(snapshot);
}

void BleBridgePane::updateEnabledState(const BleBridgeSnapshot &snapshot)
{
    const bool attached = snapshot.link == BridgeLinkState::Attached;
    const bool transportOk = m_api != nullptr && m_api->transportAvailable();
    const bool hasSession = !currentSessionId().isEmpty();

    m_refreshButton->setEnabled(transportOk);
    m_sessionCombo->setEnabled(transportOk && m_sessionCombo->count() > 0 && hasSession);
    m_attachButton->setEnabled(transportOk && hasSession);
    m_detachButton->setEnabled(snapshot.link != BridgeLinkState::Detached);
    m_openButton->setEnabled(transportOk);
    m_closeOwnedButton->setEnabled(m_api != nullptr && m_api->ownsSession());

    m_pingButton->setEnabled(attached);
    m_infoButton->setEnabled(attached);
    m_resetButton->setEnabled(attached);
    m_scanDurationSpin->setEnabled(attached);
    m_scanStartButton->setEnabled(attached);
    m_scanStopButton->setEnabled(attached && snapshot.scanning);
    m_connectButton->setEnabled(attached);
    m_connectNameButton->setEnabled(attached);
    m_disconnectButton->setEnabled(attached);
    m_readButton->setEnabled(attached);
    m_writeButton->setEnabled(attached);
    m_subscribeButton->setEnabled(attached);
    m_unsubscribeButton->setEnabled(attached);
    m_discoverButton->setEnabled(attached);
}

void BleBridgePane::syncDeviceTable(const QVector<ScanDevice> &devices)
{
    const int scroll = m_deviceTable->verticalScrollBar()->value();
    QString selected;
    const QList<QTableWidgetItem *> selectedItems = m_deviceTable->selectedItems();
    if (!selectedItems.isEmpty() && m_deviceTable->item(selectedItems.first()->row(), 0) != nullptr) {
        selected = m_deviceTable->item(selectedItems.first()->row(), 0)->text();
    }

    m_deviceTable->setRowCount(int(devices.size()));
    for (int row = 0; row < devices.size(); ++row) {
        const ScanDevice &device = devices.at(row);
        auto *address = new QTableWidgetItem(device.address);
        address->setData(Qt::UserRole, int(device.addrType));
        QString tooltip = QStringLiteral("地址类型：%1").arg(addressTypeText(device.addrType));
        if (device.hasManufacturerData) {
            tooltip += QStringLiteral("\n厂商 0x%1：%2")
                           .arg(QString::number(device.manufacturerId, 16)
                                    .rightJustified(4, QLatin1Char('0'))
                                    .toUpper(),
                                proto::formatHexBytes(device.manufacturerData.left(32)));
        }
        if (!device.flags.isEmpty()) {
            tooltip += QStringLiteral("\nFlags：%1").arg(proto::formatHexBytes(device.flags));
        }
        address->setToolTip(tooltip);
        m_deviceTable->setItem(row, 0, address);

        auto *name = new QTableWidgetItem(device.name.isEmpty() ? QStringLiteral("—") : device.name);
        m_deviceTable->setItem(row, 1, name);

        auto *rssi = new QTableWidgetItem(QString::number(device.rssi));
        rssi->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_deviceTable->setItem(row, 2, rssi);

        m_deviceTable->setItem(row, 3, new QTableWidgetItem(advTypeText(device.advType)));

        auto *services = new QTableWidgetItem(serviceUuidText(device.serviceUuids));
        services->setToolTip(serviceUuidText(device.serviceUuids));
        m_deviceTable->setItem(row, 4, services);

        auto *seen = new QTableWidgetItem(QString::number(device.seenCount));
        seen->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_deviceTable->setItem(row, 5, seen);

        if (!selected.isEmpty() && device.address == selected) {
            m_deviceTable->selectRow(row);
        }
    }
    m_deviceTable->verticalScrollBar()->setValue(scroll);
}

void BleBridgePane::syncEventTable(const QVector<BridgeEventRow> &rows)
{
    if (rows.isEmpty()) {
        if (m_eventTable->rowCount() > 0) {
            m_eventTable->setRowCount(0);
        }
        m_lastEventIndex = 0;
        return;
    }
    const quint64 first = rows.first().index;
    const quint64 newest = rows.last().index;
    const bool reset = m_lastEventIndex == 0 || newest < m_lastEventIndex
        || first > m_lastEventIndex + 1;
    QScrollBar *scroll = m_eventTable->verticalScrollBar();
    const bool atBottom = scroll->value() >= scroll->maximum();
    if (reset) {
        m_eventTable->setRowCount(int(rows.size()));
        for (int row = 0; row < rows.size(); ++row) {
            const BridgeEventRow &event = rows.at(row);
            m_eventTable->setItem(row, 0, new QTableWidgetItem(formatTime(event.wallClockMs)));
            m_eventTable->setItem(row, 1, new QTableWidgetItem(event.kind));
            m_eventTable->setItem(row, 2, new QTableWidgetItem(event.detail));
        }
    } else {
        for (const BridgeEventRow &event : rows) {
            if (event.index <= m_lastEventIndex) {
                continue;
            }
            const int row = m_eventTable->rowCount();
            m_eventTable->insertRow(row);
            m_eventTable->setItem(row, 0, new QTableWidgetItem(formatTime(event.wallClockMs)));
            m_eventTable->setItem(row, 1, new QTableWidgetItem(event.kind));
            m_eventTable->setItem(row, 2, new QTableWidgetItem(event.detail));
        }
    }
    m_lastEventIndex = newest;
    if (atBottom) {
        m_eventTable->scrollToBottom();
    }
}

void BleBridgePane::syncNotificationTable(const QVector<NotificationRow> &rows)
{
    if (rows.isEmpty()) {
        if (m_notificationTable->rowCount() > 0) {
            m_notificationTable->setRowCount(0);
        }
        m_lastNotificationIndex = 0;
        return;
    }
    const quint64 first = rows.first().index;
    const quint64 newest = rows.last().index;
    const bool reset = m_lastNotificationIndex == 0 || newest < m_lastNotificationIndex
        || first > m_lastNotificationIndex + 1;
    QScrollBar *scroll = m_notificationTable->verticalScrollBar();
    const bool atBottom = scroll->value() >= scroll->maximum();

    const auto fillRow = [this](int row, const NotificationRow &event) {
        m_notificationTable->setItem(row, 0, new QTableWidgetItem(formatTime(event.wallClockMs)));
        m_notificationTable->setItem(row, 1,
                                     new QTableWidgetItem(notificationKindText(event.subtype)));
        m_notificationTable->setItem(row, 2,
                                     new QTableWidgetItem(proto::formatUuid16(event.uuid16)));
        m_notificationTable->setItem(
            row, 3,
            new QTableWidgetItem(event.subtype == 0x01 ? QString::number(event.handle) : QStringLiteral("—")));
        m_notificationTable->setItem(row, 4,
                                     new QTableWidgetItem(QString::number(event.data.size())));
        auto *data = new QTableWidgetItem(proto::formatHexBytes(event.data.left(64)));
        data->setToolTip(proto::formatHexBytes(event.data));
        m_notificationTable->setItem(row, 5, data);
    };

    if (reset) {
        m_notificationTable->setRowCount(int(rows.size()));
        for (int row = 0; row < rows.size(); ++row) {
            fillRow(row, rows.at(row));
        }
    } else {
        for (const NotificationRow &event : rows) {
            if (event.index <= m_lastNotificationIndex) {
                continue;
            }
            const int row = m_notificationTable->rowCount();
            m_notificationTable->insertRow(row);
            fillRow(row, event);
        }
    }
    m_lastNotificationIndex = newest;
    if (atBottom) {
        m_notificationTable->scrollToBottom();
    }
}

void BleBridgePane::showOverflow(int dropped)
{
    showMessage(QStringLiteral("显示刷新过快，已丢弃 %1 次刷新（协议解析不受影响）").arg(dropped),
                false);
}

} // namespace egt::blebridge
