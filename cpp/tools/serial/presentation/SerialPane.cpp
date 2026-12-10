#include "tools/serial/presentation/SerialPane.h"

#include "core/Settings.h"
#include "tools/serial/presentation/SerialSessionView.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QVBoxLayout>

namespace egt::serial {

SerialPane::SerialPane(SerialService *service, Settings *settings, const QString &workspace,
                       QWidget *parent)
    : QWidget(parent), m_service(service), m_settings(settings), m_workspace(workspace)
{
    m_portCombo = new QComboBox(this);
    m_portCombo->setEditable(true);
    m_portCombo->setMinimumWidth(280);
    m_portCombo->setToolTip(QStringLiteral("选择物理串口或 sim:// 虚拟端点"));
    m_refreshButton = new QPushButton(QStringLiteral("刷新"), this);

    m_baudCombo = new QComboBox(this);
    m_baudCombo->setEditable(true);
    for (int baud : {9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 2000000}) {
        m_baudCombo->addItem(QString::number(baud));
    }
    m_baudCombo->setCurrentText(QStringLiteral("115200"));

    m_dataBitsCombo = new QComboBox(this);
    for (int bits : {5, 6, 7, 8}) {
        m_dataBitsCombo->addItem(QString::number(bits), bits);
    }
    m_dataBitsCombo->setCurrentIndex(3);

    m_parityCombo = new QComboBox(this);
    m_parityCombo->addItem(QStringLiteral("无校验"), static_cast<int>(Parity::None));
    m_parityCombo->addItem(QStringLiteral("偶校验"), static_cast<int>(Parity::Even));
    m_parityCombo->addItem(QStringLiteral("奇校验"), static_cast<int>(Parity::Odd));
    m_parityCombo->addItem(QStringLiteral("Mark"), static_cast<int>(Parity::Mark));
    m_parityCombo->addItem(QStringLiteral("Space"), static_cast<int>(Parity::Space));

    m_stopBitsCombo = new QComboBox(this);
    m_stopBitsCombo->addItem(QStringLiteral("1"), 1.0);
    m_stopBitsCombo->addItem(QStringLiteral("1.5"), 1.5);
    m_stopBitsCombo->addItem(QStringLiteral("2"), 2.0);

    m_flowCombo = new QComboBox(this);
    m_flowCombo->addItem(QStringLiteral("无流控"), static_cast<int>(FlowControl::None));
    m_flowCombo->addItem(QStringLiteral("XON/XOFF"), static_cast<int>(FlowControl::XonXoff));
    m_flowCombo->addItem(QStringLiteral("RTS/CTS"), static_cast<int>(FlowControl::RtsCts));

    m_encodingCombo = new QComboBox(this);
    for (const QString &encoding : {QStringLiteral("utf-8"), QStringLiteral("gbk"),
                                    QStringLiteral("gb18030"), QStringLiteral("latin-1"),
                                    QStringLiteral("ascii")}) {
        m_encodingCombo->addItem(encoding);
    }
    m_captureCheck = new QCheckBox(QStringLiteral("落盘"), this);
    m_captureCheck->setChecked(true);
    m_captureCheck->setToolTip(QStringLiteral("把原始字节与收发日志写入 sessions/serial_<时间戳>/"));
    m_openButton = new QPushButton(QStringLiteral("打开"), this);
    m_closeAllButton = new QPushButton(QStringLiteral("关闭全部"), this);
    m_status = new QLabel(QStringLiteral("未打开"), this);

    auto *row1 = new QHBoxLayout();
    row1->addWidget(new QLabel(QStringLiteral("端口"), this));
    row1->addWidget(m_portCombo, 1);
    row1->addWidget(m_refreshButton);
    row1->addWidget(new QLabel(QStringLiteral("波特率"), this));
    row1->addWidget(m_baudCombo);
    row1->addWidget(new QLabel(QStringLiteral("数据"), this));
    row1->addWidget(m_dataBitsCombo);
    row1->addWidget(new QLabel(QStringLiteral("校验"), this));
    row1->addWidget(m_parityCombo);
    row1->addWidget(new QLabel(QStringLiteral("停止"), this));
    row1->addWidget(m_stopBitsCombo);
    row1->addWidget(new QLabel(QStringLiteral("流控"), this));
    row1->addWidget(m_flowCombo);

    auto *row2 = new QHBoxLayout();
    row2->addWidget(new QLabel(QStringLiteral("编码"), this));
    row2->addWidget(m_encodingCombo);
    row2->addWidget(m_captureCheck);
    row2->addWidget(m_openButton);
    row2->addWidget(m_closeAllButton);
    row2->addWidget(m_status, 1);

    m_split = new QSplitter(Qt::Horizontal, this);
    m_split->setChildrenCollapsible(false);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row1);
    layout->addLayout(row2);
    layout->addWidget(m_split, 1);

    connect(m_refreshButton, &QPushButton::clicked, this, &SerialPane::refreshPorts);
    connect(m_openButton, &QPushButton::clicked, this, &SerialPane::openPort);
    connect(m_closeAllButton, &QPushButton::clicked, this, &SerialPane::closeAllSessions);
    connect(m_service, &SerialService::recordsReady, this, &SerialPane::onRecords);
    connect(m_service, &SerialService::sessionChanged, this, &SerialPane::onSessionChanged);
    connect(m_service, &SerialService::sessionFailed, this, &SerialPane::onSessionFailed);

    if (m_settings != nullptr) {
        const QString endpoint = m_settings->stringValue(QStringLiteral("serial/endpoint"));
        if (!endpoint.isEmpty()) {
            const int index = m_portCombo->findText(endpoint);
            if (index >= 0) {
                m_portCombo->setCurrentIndex(index);
            } else {
                m_portCombo->setCurrentText(endpoint);
            }
        }
        m_baudCombo->setCurrentText(m_settings->stringValue(
            QStringLiteral("serial/baudRate"), m_baudCombo->currentText()));
        const int dataBits = m_settings->intValue(QStringLiteral("serial/dataBits"), 8);
        const int dataIndex = m_dataBitsCombo->findData(dataBits);
        if (dataIndex >= 0) {
            m_dataBitsCombo->setCurrentIndex(dataIndex);
        }
        const int parity = m_settings->intValue(QStringLiteral("serial/parity"),
                                                static_cast<int>(Parity::None));
        const int parityIndex = m_parityCombo->findData(parity);
        if (parityIndex >= 0) {
            m_parityCombo->setCurrentIndex(parityIndex);
        }
        const QString stop = m_settings->stringValue(QStringLiteral("serial/stopBits"),
                                                     QStringLiteral("1"));
        const int stopIndex = m_stopBitsCombo->findText(stop);
        if (stopIndex >= 0) {
            m_stopBitsCombo->setCurrentIndex(stopIndex);
        }
        const int flow = m_settings->intValue(QStringLiteral("serial/flowControl"),
                                              static_cast<int>(FlowControl::None));
        const int flowIndex = m_flowCombo->findData(flow);
        if (flowIndex >= 0) {
            m_flowCombo->setCurrentIndex(flowIndex);
        }
        const QString encoding = m_settings->stringValue(QStringLiteral("serial/encoding"),
                                                         QStringLiteral("utf-8"));
        const int encodingIndex = m_encodingCombo->findText(encoding);
        if (encodingIndex >= 0) {
            m_encodingCombo->setCurrentIndex(encodingIndex);
        }
        m_captureCheck->setChecked(m_settings->boolValue(QStringLiteral("serial/capture"), true));
    }
    refreshPorts();
}

SerialPane::~SerialPane() = default;

void SerialPane::refreshPorts()
{
    const QString current = m_portCombo->currentText();
    QString error;
    const QList<PortInfo> ports = m_service->listPorts(&error);
    m_portCombo->clear();
    for (const PortInfo &port : ports) {
        m_portCombo->addItem(port.name, port.description);
        if (!port.description.isEmpty()) {
            m_portCombo->setItemData(m_portCombo->count() - 1, port.description,
                                     Qt::ToolTipRole);
        }
    }
    if (!current.isEmpty()) {
        const int index = m_portCombo->findText(current);
        if (index >= 0) {
            m_portCombo->setCurrentIndex(index);
        } else {
            m_portCombo->setCurrentText(current);
        }
    }
    if (!error.isEmpty()) {
        m_status->setText(error);
    }
}

SerialConfig SerialPane::configFromFields(QString *error) const
{
    SerialConfig config;
    config.endpoint = m_portCombo->currentText().trimmed();
    bool ok = false;
    config.baudRate = m_baudCombo->currentText().toInt(&ok);
    if (!ok) {
        if (error != nullptr) {
            *error = QStringLiteral("波特率不是整数");
        }
        return config;
    }
    config.dataBits = m_dataBitsCombo->currentData().toInt();
    config.parity = static_cast<Parity>(m_parityCombo->currentData().toInt());
    config.stopBits = m_stopBitsCombo->currentData().toDouble();
    config.flowControl = static_cast<FlowControl>(m_flowCombo->currentData().toInt());
    config.encoding = m_encodingCombo->currentText();
    return config;
}

void SerialPane::openPort()
{
    QString error;
    const SerialConfig config = configFromFields(&error);
    if (!error.isEmpty()) {
        m_status->setText(error);
        return;
    }
    openEndpoint(config.endpoint, m_captureCheck->isChecked(), false);
}

void SerialPane::openEndpoint(const QString &endpoint, bool capture, bool demo)
{
    Q_UNUSED(demo);
    QString error;
    SerialConfig config;
    config.endpoint = endpoint;
    bool ok = false;
    config.baudRate = m_baudCombo->currentText().toInt(&ok);
    if (!ok) {
        config.baudRate = 115200;
    }
    config.dataBits = m_dataBitsCombo->currentData().toInt();
    config.parity = static_cast<Parity>(m_parityCombo->currentData().toInt());
    config.stopBits = m_stopBitsCombo->currentData().toDouble();
    config.flowControl = static_cast<FlowControl>(m_flowCombo->currentData().toInt());
    config.encoding = m_encodingCombo->currentText();

    const QString id = m_service->openSession(config, capture, &error);
    if (id.isEmpty()) {
        m_status->setText(error);
        if (!demo) {
            QMessageBox::warning(this, QStringLiteral("打开失败"), error);
        }
        return;
    }
    m_ownedSessions.append(id);
    m_status->setText(QStringLiteral("正在打开 %1…").arg(endpoint));
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("serial/endpoint"), endpoint);
        m_settings->setValue(QStringLiteral("serial/baudRate"), m_baudCombo->currentText());
        m_settings->setValue(QStringLiteral("serial/dataBits"),
                             m_dataBitsCombo->currentData().toInt());
        m_settings->setValue(QStringLiteral("serial/parity"),
                             m_parityCombo->currentData().toInt());
        m_settings->setValue(QStringLiteral("serial/stopBits"),
                             m_stopBitsCombo->currentText());
        m_settings->setValue(QStringLiteral("serial/flowControl"),
                             m_flowCombo->currentData().toInt());
        m_settings->setValue(QStringLiteral("serial/encoding"),
                             m_encodingCombo->currentText());
        m_settings->setValue(QStringLiteral("serial/capture"), m_captureCheck->isChecked());
    }
}

void SerialPane::closeAllSessions()
{
    const QList<QString> owned = m_ownedSessions;
    for (const QString &id : owned) {
        m_service->closeSession(id);
    }
    m_ownedSessions.clear();
    m_status->setText(QStringLiteral("已请求关闭所有本工具打开的会话"));
}

SerialSessionView *SerialPane::ensureView(const SessionSnapshot &snapshot)
{
    if (SerialSessionView *existing = m_views.value(snapshot.id, nullptr)) {
        existing->applySnapshot(snapshot);
        return existing;
    }
    const QString id = snapshot.id;
    const FramingMode initialFraming = m_settings != nullptr
        ? static_cast<FramingMode>(m_settings->intValue(QStringLiteral("serial/framing"), 0))
        : FramingMode::Chunk;
    if (initialFraming != snapshot.framing) {
        m_service->setFraming(id, initialFraming);
    }
    auto *view = new SerialSessionView(
        id, snapshot.config, initialFraming,
        [this, id](FramingMode mode) {
            m_service->setFraming(id, mode);
            if (m_settings != nullptr) {
                m_settings->setValue(QStringLiteral("serial/framing"), static_cast<int>(mode));
            }
        },
        [this, id](const QByteArray &payload) {
            QString error;
            const qint64 accepted = m_service->send(id, payload, &error);
            if (accepted < 0) {
                if (SerialSessionView *target = m_views.value(id, nullptr)) {
                    target->appendNotice(error);
                }
            }
        },
        [this, id]() { m_service->closeSession(id); }, m_split);
    m_views.insert(id, view);
    m_split->addWidget(view);
    m_split->setStretchFactor(m_split->count() - 1, 1);
    view->applySnapshot(snapshot);
    return view;
}

void SerialPane::removeView(const QString &sessionId)
{
    SerialSessionView *view = m_views.take(sessionId);
    if (view != nullptr) {
        view->setParent(nullptr);
        view->deleteLater();
    }
    m_ownedSessions.removeAll(sessionId);
}

void SerialPane::onSessionChanged(const SessionSnapshot &snapshot)
{
    if (snapshot.state == SessionState::Closed) {
        removeView(snapshot.id);
        m_status->setText(QStringLiteral("会话已关闭"));
        return;
    }
    ensureView(snapshot);
    if (snapshot.state == SessionState::Error) {
        m_status->setText(snapshot.error);
    } else if (!snapshot.capturePath.isEmpty()) {
        m_status->setText(QStringLiteral("落盘：%1").arg(snapshot.capturePath));
    }
}

void SerialPane::onRecords(const QString &sessionId, const QList<StreamRecord> &records)
{
    if (SerialSessionView *view = m_views.value(sessionId, nullptr)) {
        view->appendRecords(records);
    }
}

void SerialPane::onSessionFailed(const QString &sessionId, const QString &message)
{
    if (SerialSessionView *view = m_views.value(sessionId, nullptr)) {
        view->appendNotice(message);
    }
    m_status->setText(message);
}

void SerialPane::startDemo()
{
    if (m_service == nullptr) {
        return;
    }
    for (const QString &endpoint : {QStringLiteral("sim://perf"), QStringLiteral("sim://echo"),
                                    QStringLiteral("sim://sensor")}) {
        if (!m_service->isEndpointBusy(endpoint)) {
            openEndpoint(endpoint, true, true);
        }
    }
}

void SerialPane::shutdown()
{
    const QList<QString> owned = m_ownedSessions;
    for (const QString &id : owned) {
        m_service->closeSession(id);
    }
    m_ownedSessions.clear();
}

} // namespace egt::serial
