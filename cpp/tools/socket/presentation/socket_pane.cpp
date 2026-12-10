#include "tools/socket/presentation/socket_pane.h"

#include "tools/socket/application/messages.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTextCursor>
#include <QVBoxLayout>

#include <algorithm>

namespace egt::socket {
namespace {

const QString kDefaultHost = QStringLiteral("127.0.0.1");
constexpr int kDefaultPort = 9000;
constexpr int kMaxBlocks = 20'000;
const QString kLoopbackHint = QStringLiteral("服务端监听与 UDP 绑定只允许 127.0.0.1 / localhost / ::1");
const QString kClientHint = QStringLiteral("可填写主机名或 IP 地址");

int sendFormatIndex(const QComboBox *combo)
{
    return combo->currentData().toInt();
}

} // namespace

SocketPane::SocketPane(NetApi *api, QWidget *parent) : QWidget(parent), m_api(api)
{
    // ---- connection row ---------------------------------------------------------
    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(netModeLabel(NetMode::TcpClient), static_cast<int>(NetMode::TcpClient));
    m_modeCombo->addItem(netModeLabel(NetMode::TcpServer), static_cast<int>(NetMode::TcpServer));
    m_modeCombo->addItem(netModeLabel(NetMode::Udp), static_cast<int>(NetMode::Udp));
    m_modeCombo->setToolTip(QStringLiteral("选择连接方式；服务端与 UDP 绑定只允许本机回环地址"));

    m_hostEdit = new QLineEdit(kDefaultHost, this);
    m_hostEdit->setMinimumWidth(140);
    m_hostEdit->setToolTip(kClientHint);

    m_portSpin = new QSpinBox(this);
    m_portSpin->setRange(1, 65'535);
    m_portSpin->setValue(kDefaultPort);
    m_portSpin->setToolTip(QStringLiteral("端口 1–65535"));

    m_actionButton = new QPushButton(netModeActionLabel(NetMode::TcpClient), this);
    m_actionButton->setDefault(true);

    m_disconnectButton = new QPushButton(QStringLiteral("断开"), this);

    m_badge = new QLabel(QStringLiteral("未连接"), this);
    m_badge->setAlignment(Qt::AlignCenter);
    m_badge->setMinimumWidth(92);

    auto *connectionRow = new QHBoxLayout();
    connectionRow->addWidget(new QLabel(QStringLiteral("模式"), this));
    connectionRow->addWidget(m_modeCombo);
    connectionRow->addWidget(new QLabel(QStringLiteral("地址"), this));
    connectionRow->addWidget(m_hostEdit, 1);
    connectionRow->addWidget(new QLabel(QStringLiteral("端口"), this));
    connectionRow->addWidget(m_portSpin);
    connectionRow->addWidget(m_actionButton);
    connectionRow->addWidget(m_disconnectButton);
    connectionRow->addWidget(m_badge);

    // ---- log toolbar ------------------------------------------------------------
    m_displayCombo = new QComboBox(this);
    m_displayCombo->addItem(displayFormatLabel(DisplayFormat::Text),
                            static_cast<int>(DisplayFormat::Text));
    m_displayCombo->addItem(displayFormatLabel(DisplayFormat::Hex),
                            static_cast<int>(DisplayFormat::Hex));
    m_displayCombo->addItem(displayFormatLabel(DisplayFormat::Mixed),
                            static_cast<int>(DisplayFormat::Mixed));
    m_displayCombo->setToolTip(QStringLiteral("接收区的显示格式（切换后重绘已有的行）"));

    m_timestampCheckbox = new QCheckBox(QStringLiteral("时间戳"), this);
    m_timestampCheckbox->setChecked(true);

    m_autoScrollCheckbox = new QCheckBox(QStringLiteral("自动滚动"), this);
    m_autoScrollCheckbox->setChecked(true);

    m_newButton = new QPushButton(QStringLiteral("新建连接"), this);
    m_newButton->setToolTip(QStringLiteral("再开一个独立的 TCP/UDP 会话（新面板，同时可见）"));
    m_newButton->setEnabled(false);

    m_closeButton = new QPushButton(QStringLiteral("关闭面板"), this);
    m_closeButton->setToolTip(QStringLiteral("只关闭这一条连接，其他连接继续工作"));
    m_closeButton->setEnabled(false);

    m_clearButton = new QPushButton(QStringLiteral("清屏"), this);

    auto *logRow = new QHBoxLayout();
    logRow->addWidget(new QLabel(QStringLiteral("显示"), this));
    logRow->addWidget(m_displayCombo);
    logRow->addWidget(m_timestampCheckbox);
    logRow->addWidget(m_autoScrollCheckbox);
    logRow->addStretch(1);
    logRow->addWidget(m_newButton);
    logRow->addWidget(m_closeButton);
    logRow->addWidget(m_clearButton);

    m_receiveView = new QPlainTextEdit(this);
    m_receiveView->setReadOnly(true);
    m_receiveView->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_receiveView->setMaximumBlockCount(kMaxBlocks);
    m_receiveView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_receiveView->setPlaceholderText(
        QStringLiteral("收到的数据、发出的数据和工具提示会显示在这里"));

    // ---- send area --------------------------------------------------------------
    m_sendFormatCombo = new QComboBox(this);
    m_sendFormatCombo->addItem(QStringLiteral("文本"), 0);
    m_sendFormatCombo->addItem(QStringLiteral("HEX"), 1);

    m_endingCombo = new QComboBox(this);
    m_endingCombo->addItem(QStringLiteral("无"), 0);
    m_endingCombo->addItem(QStringLiteral("LF"), 1);
    m_endingCombo->addItem(QStringLiteral("CRLF"), 2);
    m_endingCombo->setToolTip(QStringLiteral("发送文本/HEX 之后追加的行结束符"));

    m_sendButton = new QPushButton(QStringLiteral("发送"), this);

    auto *sendRow = new QHBoxLayout();
    sendRow->addWidget(new QLabel(QStringLiteral("发送"), this));
    sendRow->addWidget(m_sendFormatCombo);
    sendRow->addWidget(new QLabel(QStringLiteral("行结束符"), this));
    sendRow->addWidget(m_endingCombo);
    sendRow->addStretch(1);
    sendRow->addWidget(m_sendButton);

    m_sendEdit = new QPlainTextEdit(this);
    m_sendEdit->setFixedHeight(64);
    m_sendEdit->setPlaceholderText(
        QStringLiteral("要发送的文本；HEX 模式如 01 A0 FF（可含空格/逗号/0x 前缀）"));

    // ---- status -----------------------------------------------------------------
    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    m_errorLabel = new QLabel(this);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setStyleSheet(QStringLiteral("QLabel { color: #cf222e; }"));

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(connectionRow);
    layout->addLayout(logRow);
    layout->addWidget(m_receiveView, 1);
    layout->addLayout(sendRow);
    layout->addWidget(m_sendEdit);
    layout->addWidget(m_statusLabel);
    layout->addWidget(m_errorLabel);

    connect(m_actionButton, &QPushButton::clicked, this, &SocketPane::onAction);
    connect(m_disconnectButton, &QPushButton::clicked, this, &SocketPane::onDisconnect);
    connect(m_sendButton, &QPushButton::clicked, this, &SocketPane::onSend);
    connect(m_newButton, &QPushButton::clicked, this, &SocketPane::onNewConnection);
    connect(m_closeButton, &QPushButton::clicked, this, &SocketPane::onClosePane);
    connect(m_clearButton, &QPushButton::clicked, this, &SocketPane::clearLog);
    connect(m_modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &SocketPane::onModeChanged);
    connect(m_displayCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &SocketPane::onDisplayChanged);
    connect(m_timestampCheckbox, &QCheckBox::toggled, this, &SocketPane::onRenderOptionChanged);
    connect(m_autoScrollCheckbox, &QCheckBox::toggled, this, &SocketPane::onAutoScrollToggled);
    connect(m_sendFormatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                if (sendFormatIndex(m_sendFormatCombo) == 1) {
                    m_sendEdit->setPlaceholderText(
                        QStringLiteral("十六进制字节，如 01 A0 FF（可含空格/逗号/0x 前缀）"));
                } else {
                    m_sendEdit->setPlaceholderText(QStringLiteral("要发送的文本（UTF-8 编码）"));
                }
            });

    onModeChanged(m_modeCombo->currentIndex());
    applyEnabled();
    updateStatus();
}

void SocketPane::setNewConnectionHandler(std::function<void()> handler)
{
    m_newConnectionHandler = std::move(handler);
    m_newButton->setEnabled(static_cast<bool>(m_newConnectionHandler));
}

void SocketPane::setCloseHandler(std::function<void()> handler)
{
    m_closeHandler = std::move(handler);
    m_closeButton->setEnabled(static_cast<bool>(m_closeHandler));
}

void SocketPane::detachApi()
{
    m_api = nullptr;
    applyEnabled();
}

DisplayFormat SocketPane::displayFormat() const
{
    return static_cast<DisplayFormat>(m_displayCombo->currentData().toInt());
}

void SocketPane::setDisplayFormat(DisplayFormat format)
{
    const int index = m_displayCombo->findData(static_cast<int>(format));
    if (index >= 0) {
        m_displayCombo->setCurrentIndex(index);
    }
}

bool SocketPane::showTimestamp() const
{
    return m_timestampCheckbox->isChecked();
}

void SocketPane::applyMessage(const NetMessage &message)
{
    m_buffer.append(message);
    appendLine(formatMessage(message, m_display, showTimestamp()));
    updateStatus();
}

void SocketPane::applySnapshot(const NetSnapshot &snapshot)
{
    m_snapshot = snapshot;
    if (snapshot.mode) {
        const int index = m_modeCombo->findData(static_cast<int>(*snapshot.mode));
        if (index >= 0 && index != m_modeCombo->currentIndex()) {
            const QSignalBlocker blocker(m_modeCombo);
            m_modeCombo->setCurrentIndex(index);
        }
    }
    if (snapshot.endpoint) {
        if (m_hostEdit->text() != snapshot.endpoint->host()) {
            m_hostEdit->setText(snapshot.endpoint->host());
        }
        if (m_portSpin->value() != snapshot.endpoint->port()) {
            m_portSpin->setValue(snapshot.endpoint->port());
        }
    }
    updateBadge();
    m_errorLabel->setText(snapshot.error.value_or(QString()));
    applyEnabled();
    updateStatus();
}

void SocketPane::showOverflow(int dropped)
{
    if (dropped > 0) {
        appendLine(QStringLiteral("SYS 界面队列溢出，丢失 %1 条显示事件").arg(dropped));
    }
}

void SocketPane::clearLog()
{
    m_buffer.clear();
    m_receiveView->clear();
    updateStatus();
}

// ---- slots: connection --------------------------------------------------------------

void SocketPane::onModeChanged(int index)
{
    Q_UNUSED(index);
    const NetMode mode = currentMode();
    m_actionButton->setText(netModeActionLabel(mode));
    m_hostEdit->setToolTip(netModeBinds(mode) ? kLoopbackHint : kClientHint);
    showError(QString());
    applyEnabled();
    updateStatus();
}

void SocketPane::onAction()
{
    if (m_api == nullptr) {
        showError(QStringLiteral("连接已关闭"));
        return;
    }
    const NetMode mode = currentMode();
    try {
        const Endpoint endpoint(m_hostEdit->text(), m_portSpin->value());
        if (mode == NetMode::TcpClient) {
            m_api->connect(endpoint);
        } else if (mode == NetMode::TcpServer) {
            m_api->listen(endpoint);
        } else {
            m_api->bind(endpoint);
        }
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
        return;
    } catch (...) {
        showError(QStringLiteral("打开连接失败：未知错误"));
        return;
    }
    showError(QString());
}

void SocketPane::onDisconnect()
{
    if (m_api == nullptr) {
        showError(QStringLiteral("连接已关闭"));
        return;
    }
    try {
        m_api->disconnect();
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
        return;
    } catch (...) {
        showError(QStringLiteral("断开失败：未知错误"));
    }
}

void SocketPane::onNewConnection()
{
    if (!m_newConnectionHandler) {
        return;
    }
    try {
        m_newConnectionHandler();
    } catch (const std::exception &error) {
        showError(QStringLiteral("新建连接失败：%1").arg(QString::fromUtf8(error.what())));
    } catch (...) {
        showError(QStringLiteral("新建连接失败：未知错误"));
    }
}

void SocketPane::onClosePane()
{
    if (!m_closeHandler) {
        return;
    }
    std::function<void()> handler = m_closeHandler;
    // Queued: the module removes (and may delete) this pane; it must not happen
    // inside this widget's own slot frame.
    QMetaObject::invokeMethod(this, [handler]() { handler(); }, Qt::QueuedConnection);
}

// ---- slots: send --------------------------------------------------------------------

void SocketPane::onSend()
{
    if (m_api == nullptr) {
        showError(QStringLiteral("连接已关闭"));
        return;
    }
    QByteArray payload;
    try {
        payload = buildPayload();
    } catch (const HexFormatError &error) {
        showError(QStringLiteral("HEX 格式错误：%1").arg(QString::fromUtf8(error.what())));
        return;
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
        return;
    }
    if (payload.isEmpty()) {
        showError(messages::emptyPayload());
        return;
    }
    try {
        m_api->send(payload);
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
        return;
    } catch (...) {
        showError(QStringLiteral("发送失败：未知错误"));
        return;
    }
    showError(QString());
}

QByteArray SocketPane::buildPayload() const
{
    const QString text = m_sendEdit->toPlainText();
    QByteArray data;
    if (sendFormatIndex(m_sendFormatCombo) == 1) {
        data = parseHex(text);
    } else {
        data = text.toUtf8();
    }
    switch (m_endingCombo->currentData().toInt()) {
    case 1:
        data.append('\n');
        break;
    case 2:
        data.append("\r\n");
        break;
    default:
        break;
    }
    return data;
}

// ---- slots: rendering ---------------------------------------------------------------

void SocketPane::onDisplayChanged(int index)
{
    Q_UNUSED(index);
    m_display = displayFormat();
    rerenderAll();
}

void SocketPane::onRenderOptionChanged()
{
    rerenderAll();
}

void SocketPane::onAutoScrollToggled(bool checked)
{
    if (checked) {
        QScrollBar *bar = m_receiveView->verticalScrollBar();
        bar->setValue(bar->maximum());
    }
}

// ---- internals ----------------------------------------------------------------------

NetMode SocketPane::currentMode() const
{
    return static_cast<NetMode>(m_modeCombo->currentData().toInt());
}

void SocketPane::showError(const QString &message)
{
    m_errorLabel->setText(message);
}

void SocketPane::appendLine(const QString &text)
{
    QScrollBar *bar = m_receiveView->verticalScrollBar();
    const int previous = bar->value();
    QTextCursor cursor(m_receiveView->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text + QLatin1Char('\n'));
    if (m_autoScrollCheckbox->isChecked()) {
        bar->setValue(bar->maximum());
    } else {
        bar->setValue(previous);
    }
}

void SocketPane::rerenderAll()
{
    QStringList lines;
    lines.reserve(static_cast<qsizetype>(m_buffer.size()));
    for (const NetMessage &message : m_buffer.messages()) {
        lines.append(formatMessage(message, m_display, showTimestamp()));
    }
    m_receiveView->setPlainText(lines.join(QLatin1Char('\n')));
    if (m_autoScrollCheckbox->isChecked()) {
        QScrollBar *bar = m_receiveView->verticalScrollBar();
        bar->setValue(bar->maximum());
    }
}

void SocketPane::applyEnabled()
{
    const bool hasApi = m_api != nullptr;
    const bool active = hasApi && m_snapshot.isActive();
    m_modeCombo->setEnabled(hasApi && !active);
    m_hostEdit->setEnabled(hasApi && !active);
    m_portSpin->setEnabled(hasApi && !active);
    m_actionButton->setEnabled(hasApi && !active);
    m_actionButton->setText(netModeActionLabel(currentMode()));
    m_disconnectButton->setEnabled(active);
    m_sendButton->setEnabled(hasApi && m_snapshot.canSend());
}

void SocketPane::updateBadge()
{
    const NetSnapshot &snapshot = m_snapshot;
    QString text;
    QString color;
    if (snapshot.state == NetState::Idle) {
        if (snapshot.error) {
            text = QStringLiteral("失败");
            color = QStringLiteral("#cf222e");
        } else {
            text = QStringLiteral("未连接");
            color = QStringLiteral("#6e7781");
        }
    } else if (snapshot.state == NetState::Connecting) {
        text = QStringLiteral("连接中…");
        color = QStringLiteral("#bf8700");
    } else if (snapshot.state == NetState::Listening) {
        text = QStringLiteral("监听中");
        color = QStringLiteral("#0969da");
    } else if (snapshot.mode && *snapshot.mode == NetMode::Udp) {
        text = QStringLiteral("UDP 已绑定");
        color = QStringLiteral("#1a7f37");
    } else {
        text = QStringLiteral("已连接");
        color = QStringLiteral("#1a7f37");
    }
    m_badge->setText(text);
    m_badge->setStyleSheet(QStringLiteral("QLabel { color: white; background: %1; "
                                         "border-radius: 9px; padding: 2px 10px; }")
                               .arg(color));
}

void SocketPane::updateStatus()
{
    const NetSnapshot &snapshot = m_snapshot;
    QStringList parts;
    parts.append(QStringLiteral("RX %1 B").arg(snapshot.rxBytes));
    parts.append(QStringLiteral("TX %1 B").arg(snapshot.txBytes));
    if (snapshot.peer) {
        parts.append(QStringLiteral("对端 %1").arg(*snapshot.peer));
    }
    if (snapshot.mode && *snapshot.mode == NetMode::TcpServer && snapshot.clients > 0) {
        parts.append(QStringLiteral("客户端 %1").arg(snapshot.clients));
    }
    if (snapshot.mode) {
        parts.append(netModeLabel(*snapshot.mode));
    }
    if (snapshot.endpoint) {
        parts.append(snapshot.endpoint->toString());
    }
    if (m_buffer.dropped() > 0) {
        parts.append(QStringLiteral("日志已淘汰 %1 条").arg(m_buffer.dropped()));
    }
    m_statusLabel->setText(parts.join(QStringLiteral(" · ")));
}

} // namespace egt::socket
