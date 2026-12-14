#include "tools/modbus/presentation/pane.h"

#include "core/Settings.h"
#include "tools/modbus/domain/errors.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDateTime>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStringList>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace egt::modbus {
namespace {

QString separatedHex(const QByteArray &bytes)
{
    QStringList parts;
    parts.reserve(bytes.size());
    for (char raw : bytes) {
        parts.append(QStringLiteral("%1").arg(static_cast<quint8>(raw), 2, 16, QLatin1Char('0')));
    }
    return parts.join(QLatin1Char(' '));
}

QStringList splitValues(const QString &text)
{
    return text.split(QRegularExpression(QStringLiteral("[\\s,;]+")), Qt::SkipEmptyParts);
}

bool parseCoilToken(const QString &token, bool *ok)
{
    const QString lower = token.trimmed().toLower();
    if (lower == QStringLiteral("1") || lower == QStringLiteral("on")
        || lower == QStringLiteral("true")) {
        *ok = true;
        return true;
    }
    if (lower == QStringLiteral("0") || lower == QStringLiteral("off")
        || lower == QStringLiteral("false")) {
        *ok = true;
        return false;
    }
    *ok = false;
    return false;
}

QTableWidgetItem *readOnlyItem(const QString &text)
{
    auto *item = new QTableWidgetItem(text);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    return item;
}

} // namespace

ModbusPane::ModbusPane(ModbusApi *api, Settings *settings, QWidget *parent)
    : QWidget(parent), m_api(api), m_settings(settings)
{
    buildUi();
    loadSettings();
    const QString preferredSession =
        m_settings != nullptr ? m_settings->stringValue(QStringLiteral("modbus/sessionId")) : QString();
    refreshSessionCombo(preferredSession);
    updateModeRows();
    updateFunctionRows();
    refreshControls();
    if (m_api != nullptr) {
        try {
            applySnapshot(m_api->snapshot());
        } catch (const std::exception &error) {
            showError(QStringLiteral("读取当前状态失败：%1").arg(QString::fromUtf8(error.what())));
        }
    }
}

void ModbusPane::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);

    auto *connectionGroup = new QGroupBox(QStringLiteral("连接"), this);
    auto *connectionLayout = new QVBoxLayout(connectionGroup);

    auto *modeRow = new QHBoxLayout();
    modeRow->addWidget(new QLabel(QStringLiteral("模式"), connectionGroup));
    m_modeCombo = new QComboBox(connectionGroup);
    m_modeCombo->addItem(QStringLiteral("TCP"), static_cast<int>(ModbusMode::Tcp));
    m_modeCombo->addItem(QStringLiteral("RTU"), static_cast<int>(ModbusMode::Rtu));
    modeRow->addWidget(m_modeCombo);
    modeRow->addSpacing(12);
    m_connectButton = new QPushButton(QStringLiteral("连接"), connectionGroup);
    m_disconnectButton = new QPushButton(QStringLiteral("断开"), connectionGroup);
    modeRow->addWidget(m_connectButton);
    modeRow->addWidget(m_disconnectButton);
    modeRow->addStretch(1);
    m_badge = new QLabel(connectionGroup);
    m_badge->setMinimumWidth(80);
    modeRow->addWidget(m_badge);
    connectionLayout->addLayout(modeRow);

    m_tcpRow = new QWidget(connectionGroup);
    auto *tcpLayout = new QHBoxLayout(m_tcpRow);
    tcpLayout->setContentsMargins(0, 0, 0, 0);
    tcpLayout->addWidget(new QLabel(QStringLiteral("主机"), m_tcpRow));
    m_hostEdit = new QLineEdit(QStringLiteral("127.0.0.1"), m_tcpRow);
    m_hostEdit->setMinimumWidth(180);
    tcpLayout->addWidget(m_hostEdit);
    tcpLayout->addWidget(new QLabel(QStringLiteral("端口"), m_tcpRow));
    m_portSpin = new QSpinBox(m_tcpRow);
    m_portSpin->setRange(1, 65'535);
    m_portSpin->setValue(502);
    tcpLayout->addWidget(m_portSpin);
    tcpLayout->addStretch(1);
    connectionLayout->addWidget(m_tcpRow);

    m_rtuRow = new QWidget(connectionGroup);
    auto *rtuLayout = new QHBoxLayout(m_rtuRow);
    rtuLayout->setContentsMargins(0, 0, 0, 0);
    rtuLayout->addWidget(new QLabel(QStringLiteral("已有会话"), m_rtuRow));
    m_sessionCombo = new QComboBox(m_rtuRow);
    m_sessionCombo->setMinimumWidth(210);
    rtuLayout->addWidget(m_sessionCombo);
    m_refreshSessionsButton = new QPushButton(QStringLiteral("刷新"), m_rtuRow);
    rtuLayout->addWidget(m_refreshSessionsButton);
    rtuLayout->addWidget(new QLabel(QStringLiteral("或端点"), m_rtuRow));
    m_endpointEdit = new QLineEdit(m_rtuRow);
    m_endpointEdit->setPlaceholderText(QStringLiteral("/dev/tty.usbserial-… 或 COM3"));
    m_endpointEdit->setMinimumWidth(200);
    rtuLayout->addWidget(m_endpointEdit);
    rtuLayout->addWidget(new QLabel(QStringLiteral("波特率"), m_rtuRow));
    m_baudSpin = new QSpinBox(m_rtuRow);
    m_baudSpin->setRange(300, 4'000'000);
    m_baudSpin->setSingleStep(100);
    m_baudSpin->setValue(115200);
    rtuLayout->addWidget(m_baudSpin);
    rtuLayout->addStretch(1);
    connectionLayout->addWidget(m_rtuRow);

    auto *timeoutRow = new QHBoxLayout();
    timeoutRow->addWidget(new QLabel(QStringLiteral("超时 (ms)"), connectionGroup));
    m_timeoutSpin = new QSpinBox(connectionGroup);
    m_timeoutSpin->setRange(100, 60'000);
    m_timeoutSpin->setSingleStep(100);
    m_timeoutSpin->setValue(2000);
    timeoutRow->addWidget(m_timeoutSpin);
    m_hintLabel = new QLabel(connectionGroup);
    m_hintLabel->setWordWrap(true);
    m_hintLabel->setStyleSheet(QStringLiteral("color: palette(mid);"));
    timeoutRow->addSpacing(12);
    timeoutRow->addWidget(m_hintLabel, 1);
    connectionLayout->addLayout(timeoutRow);

    m_errorLabel = new QLabel(connectionGroup);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setStyleSheet(QStringLiteral("color: #b00020;"));
    connectionLayout->addWidget(m_errorLabel);

    layout->addWidget(connectionGroup);

    auto *requestGroup = new QGroupBox(QStringLiteral("请求"), this);
    auto *requestLayout = new QVBoxLayout(requestGroup);

    auto *requestRow = new QHBoxLayout();
    requestRow->addWidget(new QLabel(QStringLiteral("功能"), requestGroup));
    m_functionCombo = new QComboBox(requestGroup);
    m_functionCombo->setMinimumWidth(190);
    for (FunctionCode function :
         {FunctionCode::ReadCoils, FunctionCode::ReadDiscreteInputs,
          FunctionCode::ReadHoldingRegisters, FunctionCode::ReadInputRegisters,
          FunctionCode::WriteSingleCoil, FunctionCode::WriteSingleRegister,
          FunctionCode::WriteMultipleCoils, FunctionCode::WriteMultipleRegisters}) {
        m_functionCombo->addItem(functionCodeLabel(function),
                                 static_cast<int>(functionCodeByte(function)));
    }
    requestRow->addWidget(m_functionCombo);
    requestRow->addWidget(new QLabel(QStringLiteral("单元 ID"), requestGroup));
    m_unitSpin = new QSpinBox(requestGroup);
    m_unitSpin->setRange(0, 255);
    m_unitSpin->setValue(1);
    requestRow->addWidget(m_unitSpin);
    requestRow->addWidget(new QLabel(QStringLiteral("地址"), requestGroup));
    m_addressSpin = new QSpinBox(requestGroup);
    m_addressSpin->setRange(0, 65'535);
    m_addressSpin->setValue(0);
    requestRow->addWidget(m_addressSpin);
    requestRow->addWidget(new QLabel(QStringLiteral("数量"), requestGroup));
    m_quantitySpin = new QSpinBox(requestGroup);
    m_quantitySpin->setRange(1, MaxReadCoils);
    m_quantitySpin->setValue(10);
    requestRow->addWidget(m_quantitySpin);
    requestRow->addStretch(1);
    requestLayout->addLayout(requestRow);

    m_coilValueRow = new QWidget(requestGroup);
    auto *coilLayout = new QHBoxLayout(m_coilValueRow);
    coilLayout->setContentsMargins(0, 0, 0, 0);
    coilLayout->addWidget(new QLabel(QStringLiteral("线圈值"), m_coilValueRow));
    m_coilValueCombo = new QComboBox(m_coilValueRow);
    m_coilValueCombo->addItem(QStringLiteral("OFF"), 0);
    m_coilValueCombo->addItem(QStringLiteral("ON"), 1);
    coilLayout->addWidget(m_coilValueCombo);
    coilLayout->addStretch(1);
    requestLayout->addWidget(m_coilValueRow);

    m_registerValueRow = new QWidget(requestGroup);
    auto *registerLayout = new QHBoxLayout(m_registerValueRow);
    registerLayout->setContentsMargins(0, 0, 0, 0);
    registerLayout->addWidget(new QLabel(QStringLiteral("寄存器值"), m_registerValueRow));
    m_registerValueSpin = new QSpinBox(m_registerValueRow);
    m_registerValueSpin->setRange(0, 65'535);
    registerLayout->addWidget(m_registerValueSpin);
    registerLayout->addStretch(1);
    requestLayout->addWidget(m_registerValueRow);

    m_multiValueRow = new QWidget(requestGroup);
    auto *multiLayout = new QHBoxLayout(m_multiValueRow);
    multiLayout->setContentsMargins(0, 0, 0, 0);
    multiLayout->addWidget(new QLabel(QStringLiteral("值列表"), m_multiValueRow));
    m_valuesEdit = new QLineEdit(m_multiValueRow);
    m_valuesEdit->setPlaceholderText(QStringLiteral("逗号或空格分隔，例如 1,0,1"));
    multiLayout->addWidget(m_valuesEdit, 1);
    requestLayout->addWidget(m_multiValueRow);

    m_writeHint = new QLabel(
        QStringLiteral("写请求会改变从站状态：请核对单元 ID、地址与写入值。"), requestGroup);
    m_writeHint->setObjectName(QStringLiteral("modbus.writeHint"));
    m_writeHint->setWordWrap(true);
    m_writeHint->setStyleSheet(QStringLiteral("color: #b26a00;"));
    m_writeHint->setVisible(false);
    requestLayout->addWidget(m_writeHint);

    auto *sendRow = new QHBoxLayout();
    m_sendButton = new QPushButton(QStringLiteral("发送"), requestGroup);
    m_sendButton->setMinimumWidth(100);
    sendRow->addWidget(m_sendButton);
    sendRow->addSpacing(12);
    m_statusLabel = new QLabel(requestGroup);
    m_statusLabel->setWordWrap(true);
    sendRow->addWidget(m_statusLabel, 1);
    requestLayout->addLayout(sendRow);

    layout->addWidget(requestGroup);

    auto *responseGroup = new QGroupBox(QStringLiteral("响应"), this);
    auto *responseLayout = new QVBoxLayout(responseGroup);
    responseLayout->addWidget(new QLabel(QStringLiteral("响应帧（HEX）"), responseGroup));
    m_responseHex = new QPlainTextEdit(responseGroup);
    m_responseHex->setReadOnly(true);
    m_responseHex->setMaximumBlockCount(200);
    m_responseHex->setMinimumHeight(52);
    m_responseHex->setMaximumHeight(90);
    responseLayout->addWidget(m_responseHex);
    responseLayout->addWidget(new QLabel(QStringLiteral("解码结果"), responseGroup));
    m_responseTable = new QTableWidget(0, 3, responseGroup);
    m_responseTable->setHorizontalHeaderLabels(
        {QStringLiteral("序号"), QStringLiteral("地址"), QStringLiteral("值")});
    m_responseTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_responseTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_responseTable->verticalHeader()->setVisible(false);
    m_responseTable->horizontalHeader()->setStretchLastSection(true);
    m_responseTable->setMinimumHeight(140);
    responseLayout->addWidget(m_responseTable, 1);
    layout->addWidget(responseGroup, 1);

    auto *logGroup = new QGroupBox(QStringLiteral("日志"), this);
    auto *logLayout = new QVBoxLayout(logGroup);
    auto *logHeader = new QHBoxLayout();
    m_clearLogButton = new QPushButton(QStringLiteral("清空日志"), logGroup);
    logHeader->addWidget(m_clearLogButton);
    logHeader->addStretch(1);
    logLayout->addLayout(logHeader);
    m_logView = new QPlainTextEdit(logGroup);
    m_logView->setReadOnly(true);
    m_logView->setMaximumBlockCount(LogBlockLimit);
    m_logView->setMinimumHeight(110);
    logLayout->addWidget(m_logView);
    layout->addWidget(logGroup);

    QObject::connect(m_modeCombo, &QComboBox::currentIndexChanged, this,
                     [this](int) { onModeChanged(); });
    QObject::connect(m_functionCombo, &QComboBox::currentIndexChanged, this,
                     [this](int) { onFunctionChanged(); });
    QObject::connect(m_connectButton, &QPushButton::clicked, this,
                     [this]() { onConnect(); });
    QObject::connect(m_disconnectButton, &QPushButton::clicked, this,
                     [this]() { onDisconnect(); });
    QObject::connect(m_sendButton, &QPushButton::clicked, this, [this]() { onSend(); });
    QObject::connect(m_refreshSessionsButton, &QPushButton::clicked, this,
                     [this]() { onRefreshSessions(); });
    QObject::connect(m_clearLogButton, &QPushButton::clicked, this,
                     [this]() { onClearLog(); });
}

void ModbusPane::loadSettings()
{
    if (m_settings == nullptr) {
        return;
    }
    const QSignalBlocker modeBlocker(m_modeCombo);
    const QSignalBlocker functionBlocker(m_functionCombo);

    const QString mode = m_settings->stringValue(QStringLiteral("modbus/mode"),
                                                 QStringLiteral("tcp"));
    m_modeCombo->setCurrentIndex(mode == QStringLiteral("rtu") ? 1 : 0);
    m_hostEdit->setText(m_settings->stringValue(QStringLiteral("modbus/host"),
                                                QStringLiteral("127.0.0.1")));
    m_portSpin->setValue(m_settings->intValue(QStringLiteral("modbus/port"), 502));
    m_endpointEdit->setText(m_settings->stringValue(QStringLiteral("modbus/endpoint")));
    m_baudSpin->setValue(m_settings->intValue(QStringLiteral("modbus/baud"), 115200));
    m_timeoutSpin->setValue(m_settings->intValue(QStringLiteral("modbus/timeoutMs"), 2000));
    m_unitSpin->setValue(m_settings->intValue(QStringLiteral("modbus/unitId"), 1));
    m_addressSpin->setValue(m_settings->intValue(QStringLiteral("modbus/address"), 0));
    m_quantitySpin->setValue(m_settings->intValue(QStringLiteral("modbus/quantity"), 10));

    const int storedFunction = m_settings->intValue(
        QStringLiteral("modbus/function"), static_cast<int>(functionCodeByte(FunctionCode::ReadHoldingRegisters)));
    const int index = functionIndex(storedFunction);
    if (index >= 0) {
        m_functionCombo->setCurrentIndex(index);
    }
    m_coilValueCombo->setCurrentIndex(
        m_settings->intValue(QStringLiteral("modbus/coilValue"), 0) != 0 ? 1 : 0);
    m_registerValueSpin->setValue(
        m_settings->intValue(QStringLiteral("modbus/registerValue"), 0));
    m_valuesEdit->setText(m_settings->stringValue(QStringLiteral("modbus/values")));
}

void ModbusPane::persistSettings()
{
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("modbus/mode"),
                             m_modeCombo->currentIndex() == 1 ? QStringLiteral("rtu")
                                                              : QStringLiteral("tcp"));
        m_settings->setValue(QStringLiteral("modbus/host"), m_hostEdit->text());
        m_settings->setValue(QStringLiteral("modbus/port"), m_portSpin->value());
        m_settings->setValue(QStringLiteral("modbus/sessionId"),
                             m_sessionCombo->currentData().toString());
        m_settings->setValue(QStringLiteral("modbus/endpoint"), m_endpointEdit->text());
        m_settings->setValue(QStringLiteral("modbus/baud"), m_baudSpin->value());
        m_settings->setValue(QStringLiteral("modbus/timeoutMs"), m_timeoutSpin->value());
        m_settings->setValue(QStringLiteral("modbus/unitId"), m_unitSpin->value());
        m_settings->setValue(QStringLiteral("modbus/function"),
                             static_cast<int>(functionCodeByte(currentFunction())));
        m_settings->setValue(QStringLiteral("modbus/address"), m_addressSpin->value());
        m_settings->setValue(QStringLiteral("modbus/quantity"), m_quantitySpin->value());
        m_settings->setValue(QStringLiteral("modbus/coilValue"),
                             m_coilValueCombo->currentData().toInt());
        m_settings->setValue(QStringLiteral("modbus/registerValue"),
                             m_registerValueSpin->value());
        m_settings->setValue(QStringLiteral("modbus/values"), m_valuesEdit->text());
        m_settings->sync();
    } catch (const std::exception &error) {
        showError(QStringLiteral("保存设置失败：%1").arg(QString::fromUtf8(error.what())));
    }
}

FunctionCode ModbusPane::currentFunction() const
{
    return static_cast<FunctionCode>(m_functionCombo->currentData().toInt());
}

int ModbusPane::functionIndex(int functionByte) const
{
    for (int index = 0; index < m_functionCombo->count(); ++index) {
        if (m_functionCombo->itemData(index).toInt() == functionByte) {
            return index;
        }
    }
    return -1;
}

ModbusConnectionConfig ModbusPane::configFromFields() const
{
    ModbusConnectionConfig config;
    config.mode = m_modeCombo->currentIndex() == 1 ? ModbusMode::Rtu : ModbusMode::Tcp;
    config.host = m_hostEdit->text();
    config.port = m_portSpin->value();
    config.sessionId = m_sessionCombo->currentData().toString();
    config.endpoint = m_endpointEdit->text();
    config.baudRate = m_baudSpin->value();
    config.timeoutMs = m_timeoutSpin->value();
    return config;
}

ModbusRequest ModbusPane::requestFromFields() const
{
    const FunctionCode function = currentFunction();
    const int unitId = m_unitSpin->value();
    const int address = m_addressSpin->value();

    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
        return ModbusRequest::read(function, unitId, address, m_quantitySpin->value());
    case FunctionCode::WriteSingleCoil:
        return ModbusRequest::writeCoil(unitId, address,
                                        m_coilValueCombo->currentData().toInt() != 0);
    case FunctionCode::WriteSingleRegister:
        return ModbusRequest::writeRegister(
            unitId, address, static_cast<quint16>(m_registerValueSpin->value()));
    case FunctionCode::WriteMultipleCoils: {
        const QStringList tokens = splitValues(m_valuesEdit->text());
        if (tokens.isEmpty()) {
            throw ModbusValidationError("请填写线圈值，例如 1,0,1");
        }
        QList<bool> values;
        values.reserve(tokens.size());
        for (const QString &token : tokens) {
            bool ok = false;
            const bool value = parseCoilToken(token, &ok);
            if (!ok) {
                throw ModbusValidationError(
                    QStringLiteral("线圈值 %1 非法，只接受 0/1/on/off").arg(token).toStdString());
            }
            values.append(value);
        }
        return ModbusRequest::writeCoils(unitId, address, values);
    }
    case FunctionCode::WriteMultipleRegisters: {
        const QStringList tokens = splitValues(m_valuesEdit->text());
        if (tokens.isEmpty()) {
            throw ModbusValidationError("请填写寄存器值，例如 0,100,65535");
        }
        QList<quint16> values;
        values.reserve(tokens.size());
        for (const QString &token : tokens) {
            bool ok = false;
            const int value = token.toInt(&ok);
            if (!ok || value < 0 || value > 65'535) {
                throw ModbusValidationError(
                    QStringLiteral("寄存器值 %1 非法，必须在 0–65535").arg(token).toStdString());
            }
            values.append(static_cast<quint16>(value));
        }
        return ModbusRequest::writeRegisters(unitId, address, values);
    }
    }
    throw ModbusValidationError("不支持的功能码");
}

void ModbusPane::onModeChanged()
{
    updateModeRows();
    if (m_modeCombo->currentIndex() == 1) {
        refreshSessionCombo();
    }
    refreshControls();
}

void ModbusPane::onFunctionChanged()
{
    updateFunctionRows();
}

void ModbusPane::updateModeRows()
{
    const bool rtu = m_modeCombo->currentIndex() == 1;
    m_tcpRow->setVisible(!rtu);
    m_rtuRow->setVisible(rtu);
    if (rtu) {
        m_hintLabel->setText(QStringLiteral(
            "选择已有会话只接入、不改动硬件；填写端点后连接会打开真实串口（翻转 DTR/RTS）。"));
    } else {
        m_hintLabel->setText(QStringLiteral(
            "通过 TCP 连接 Modbus TCP 从站，事务 ID 用于关联请求与响应。"));
    }
}

void ModbusPane::updateFunctionRows()
{
    const FunctionCode function = currentFunction();
    const bool read = isReadFunction(function);
    const bool singleCoil = function == FunctionCode::WriteSingleCoil;
    const bool singleRegister = function == FunctionCode::WriteSingleRegister;
    const bool multi = function == FunctionCode::WriteMultipleCoils
                       || function == FunctionCode::WriteMultipleRegisters;

    m_coilValueRow->setVisible(singleCoil);
    m_registerValueRow->setVisible(singleRegister);
    m_multiValueRow->setVisible(multi);
    // Writes mutate the slave: keep the warning visible for every write
    // function and out of the way for reads.
    m_writeHint->setVisible(!read);
    m_quantitySpin->setEnabled(read);
    if (read) {
        m_quantitySpin->setMaximum(maxReadQuantity(function));
    }
    if (function == FunctionCode::WriteMultipleCoils) {
        m_valuesEdit->setPlaceholderText(QStringLiteral("线圈值，逗号或空格分隔，例如 1,0,1"));
        if (m_valuesEdit->text().trimmed().isEmpty()) {
            m_valuesEdit->setText(QStringLiteral("1,0,1"));
        }
    } else if (function == FunctionCode::WriteMultipleRegisters) {
        m_valuesEdit->setPlaceholderText(QStringLiteral("寄存器值，例如 0,100,65535"));
        if (m_valuesEdit->text().trimmed().isEmpty()) {
            m_valuesEdit->setText(QStringLiteral("0,100,65535"));
        }
    }
}

void ModbusPane::refreshSessionCombo(const QString &preferred)
{
    if (m_api == nullptr) {
        return;
    }
    const QString wanted =
        preferred.isNull() ? m_sessionCombo->currentData().toString() : preferred;
    QList<ModbusSerialSession> sessions;
    try {
        sessions = m_api->serialSessions();
    } catch (const std::exception &error) {
        showError(QStringLiteral("读取串口会话失败：%1").arg(QString::fromUtf8(error.what())));
        return;
    } catch (...) {
        showError(QStringLiteral("读取串口会话失败"));
        return;
    }

    const QSignalBlocker blocker(m_sessionCombo);
    m_sessionCombo->clear();
    m_sessionCombo->addItem(QStringLiteral("（新建串口会话，使用右侧端点）"), QString());
    for (const ModbusSerialSession &session : sessions) {
        const QString label = session.label.isEmpty()
                                  ? session.id
                                  : QStringLiteral("%1 · %2").arg(session.id, session.label);
        m_sessionCombo->addItem(label, session.id);
    }
    if (!wanted.isEmpty()) {
        const int index = m_sessionCombo->findData(wanted);
        if (index >= 0) {
            m_sessionCombo->setCurrentIndex(index);
        }
    }
}

void ModbusPane::refreshControls()
{
    const bool active = m_snapshot.isActive();
    m_modeCombo->setEnabled(!active);
    m_hostEdit->setEnabled(!active);
    m_portSpin->setEnabled(!active);
    m_sessionCombo->setEnabled(!active);
    m_refreshSessionsButton->setEnabled(!active);
    m_endpointEdit->setEnabled(!active);
    m_baudSpin->setEnabled(!active);
    m_timeoutSpin->setEnabled(!active);
    m_connectButton->setEnabled(!active);
    m_disconnectButton->setEnabled(active);
    m_sendButton->setEnabled(m_snapshot.canSend());
    m_badge->setText(modbusLinkStateLabel(m_snapshot.state));

    m_statusLabel->setText(
        QStringLiteral("请求 %1 · 响应 %2 · 超时 %3 · 异常 %4 · 协议错误 %5 · TX %6 B · RX %7 B · 事务 %8")
            .arg(m_snapshot.requests)
            .arg(m_snapshot.responses)
            .arg(m_snapshot.timeouts)
            .arg(m_snapshot.exceptions)
            .arg(m_snapshot.protocolErrors)
            .arg(m_snapshot.txBytes)
            .arg(m_snapshot.rxBytes)
            .arg(m_snapshot.lastTransactionId));
}

void ModbusPane::onConnect()
{
    clearLocalError();
    if (m_api == nullptr) {
        showError(QStringLiteral("Modbus 服务不可用"));
        return;
    }
    try {
        m_api->connect(configFromFields());
        persistSettings();
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
    } catch (...) {
        showError(QStringLiteral("连接失败：未知错误"));
    }
}

void ModbusPane::onDisconnect()
{
    clearLocalError();
    if (m_api == nullptr) {
        showError(QStringLiteral("Modbus 服务不可用"));
        return;
    }
    try {
        m_api->disconnect();
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
    } catch (...) {
        showError(QStringLiteral("断开失败：未知错误"));
    }
}

void ModbusPane::onSend()
{
    clearLocalError();
    if (m_api == nullptr) {
        showError(QStringLiteral("Modbus 服务不可用"));
        return;
    }
    try {
        const ModbusRequest request = requestFromFields();
        m_api->submit(request);
        persistSettings();
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
    } catch (...) {
        showError(QStringLiteral("发送失败：未知错误"));
    }
}

void ModbusPane::onRefreshSessions()
{
    clearLocalError();
    refreshSessionCombo();
}

void ModbusPane::onClearLog()
{
    clearLog();
}

void ModbusPane::applySnapshot(const ModbusSnapshot &snapshot)
{
    m_snapshot = snapshot;
    refreshControls();
    renderResponse();
    if (snapshot.error) {
        m_errorLabel->setText(*snapshot.error);
    } else if (m_localError.isEmpty()) {
        m_errorLabel->clear();
    }
}

void ModbusPane::applyLog(const ModbusLogEvent &event)
{
    appendLogLine(event);
}

void ModbusPane::showOverflow(int dropped)
{
    ModbusLogEvent event;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * 1'000'000;
    event.level = ModbusLogLevel::Warning;
    event.text = QStringLiteral("界面显示队列溢出，丢弃了 %1 条事件").arg(dropped);
    appendLogLine(event);
}

void ModbusPane::clearLog()
{
    m_logView->clear();
}

void ModbusPane::renderResponse()
{
    if (!m_snapshot.lastResponse) {
        m_responseHex->clear();
        m_responseTable->setRowCount(0);
        return;
    }
    const ModbusResponse &response = *m_snapshot.lastResponse;
    const QByteArray raw =
        m_snapshot.lastRxFrame.isEmpty() ? response.rawPdu : m_snapshot.lastRxFrame;
    m_responseHex->setPlainText(separatedHex(raw));

    m_responseTable->setRowCount(0);
    if (response.exception) {
        m_responseTable->insertRow(0);
        m_responseTable->setItem(0, 0, readOnlyItem(QStringLiteral("—")));
        m_responseTable->setItem(
            0, 1,
            readOnlyItem(QStringLiteral("异常 0x%1")
                             .arg(response.exceptionCode, 2, 16, QLatin1Char('0'))));
        m_responseTable->setItem(0, 2,
                                 readOnlyItem(exceptionCodeLabel(response.exceptionCode)));
        m_responseTable->resizeColumnsToContents();
        return;
    }

    const int count = !response.coils.isEmpty()
                          ? static_cast<int>(response.coils.size())
                          : static_cast<int>(response.registers.size());
    if (count <= 0) {
        return;
    }
    const int shown = std::min(count, ResponseRowLimit);
    m_responseTable->setRowCount(shown);
    for (int index = 0; index < shown; ++index) {
        const int address = response.address + index;
        m_responseTable->setItem(index, 0, readOnlyItem(QString::number(index)));
        m_responseTable->setItem(index, 1, readOnlyItem(QString::number(address)));
        if (!response.coils.isEmpty()) {
            m_responseTable->setItem(
                index, 2, readOnlyItem(response.coils.at(index) ? QStringLiteral("ON")
                                                                : QStringLiteral("OFF")));
        } else {
            const quint16 value = response.registers.at(index);
            m_responseTable->setItem(
                index, 2,
                readOnlyItem(QStringLiteral("%1 (0x%2)")
                                 .arg(value)
                                 .arg(value, 4, 16, QLatin1Char('0'))));
        }
    }
    if (count > shown) {
        const int row = m_responseTable->rowCount();
        m_responseTable->insertRow(row);
        m_responseTable->setItem(row, 0, readOnlyItem(QStringLiteral("…")));
        m_responseTable->setItem(
            row, 1,
            readOnlyItem(QStringLiteral("还有 %1 项未显示").arg(count - shown)));
        m_responseTable->setItem(row, 2, readOnlyItem(QString()));
    }
    m_responseTable->resizeColumnsToContents();
}

void ModbusPane::appendLogLine(const ModbusLogEvent &event)
{
    const QDateTime when =
        QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(event.timestampNs / 1'000'000));
    m_logView->appendPlainText(QStringLiteral("[%1] %2 %3")
                                   .arg(when.toString(QStringLiteral("HH:mm:ss.zzz")),
                                        modbusLogLevelLabel(event.level), event.text));
}

void ModbusPane::showError(const QString &message)
{
    m_localError = message;
    m_errorLabel->setText(message);
}

void ModbusPane::clearLocalError()
{
    m_localError.clear();
    if (m_snapshot.error) {
        m_errorLabel->setText(*m_snapshot.error);
    } else {
        m_errorLabel->clear();
    }
}

bool ModbusPane::rtuRowVisible() const
{
    return !m_rtuRow->isHidden();
}

bool ModbusPane::tcpRowVisible() const
{
    return !m_tcpRow->isHidden();
}

bool ModbusPane::coilValueRowVisible() const
{
    return !m_coilValueRow->isHidden();
}

bool ModbusPane::registerValueRowVisible() const
{
    return !m_registerValueRow->isHidden();
}

bool ModbusPane::multiValueRowVisible() const
{
    return !m_multiValueRow->isHidden();
}

void ModbusPane::detachApi()
{
    m_api = nullptr;
    refreshControls();
    m_sendButton->setEnabled(false);
}

void ModbusPane::detachSettings()
{
    m_settings = nullptr;
}

} // namespace egt::modbus
