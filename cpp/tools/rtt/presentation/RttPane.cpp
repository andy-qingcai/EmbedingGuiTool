#include "presentation/RttPane.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>

namespace egt::rtt {

namespace {

constexpr char ServerHint[] =
    "支持 J-Link GDB Server、pyOCD gdbserver、OpenOCD；"
    "DAPLink / CMSIS-DAP 可先用 pyocd gdbserver 暴露，再连接本工具。";

constexpr char ErrorColor[] = "#cf222e";
constexpr char NoticeColor[] = "#9a6700";

QString stateLabel(RttState state)
{
    switch (state) {
    case RttState::Disconnected:
        return QStringLiteral("未连接");
    case RttState::Connecting:
        return QStringLiteral("连接中…");
    case RttState::Connected:
        return QStringLiteral("已连接");
    case RttState::Scanning:
        return QStringLiteral("扫描中…");
    case RttState::Streaming:
        return QStringLiteral("接收中");
    case RttState::Error:
        return QStringLiteral("出错");
    }
    return QStringLiteral("未连接");
}

QString stateColor(RttState state)
{
    switch (state) {
    case RttState::Disconnected:
        return QStringLiteral("#6e7781");
    case RttState::Connecting:
        return QStringLiteral("#9a6700");
    case RttState::Connected:
        return QStringLiteral("#1a7f37");
    case RttState::Scanning:
        return QStringLiteral("#9a6700");
    case RttState::Streaming:
        return QStringLiteral("#0969da");
    case RttState::Error:
        return QStringLiteral("#cf222e");
    }
    return QStringLiteral("#6e7781");
}

QLabel *styledLabel(const QString &text, const QString &color)
{
    auto *label = new QLabel(text);
    label->setWordWrap(false);
    label->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
    return label;
}

QString timestampPrefix(qint64 timestampNs)
{
    const QDateTime moment = QDateTime::fromMSecsSinceEpoch(timestampNs / 1000000);
    return QStringLiteral("[%1] ").arg(moment.toString(QStringLiteral("HH:mm:ss.zzz")));
}

QByteArray formatHex(const QByteArray &data)
{
    return data.toHex(' ').toUpper();
}

bool isSeparator(QChar ch)
{
    return ch.isSpace() || ch == QLatin1Char(',') || ch == QLatin1Char(';')
        || ch == QLatin1Char(':') || ch == QLatin1Char('-');
}

QByteArray parseHexText(const QString &text, QString *error)
{
    QString digits;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (isSeparator(ch)) {
            continue;
        }
        if (ch == QLatin1Char('0') && i + 1 < text.size()
            && (text.at(i + 1) == QLatin1Char('x') || text.at(i + 1) == QLatin1Char('X'))) {
            ++i;
            continue;
        }
        digits.append(ch);
    }
    if (digits.isEmpty()) {
        return {};
    }
    for (int i = 0; i < digits.size(); ++i) {
        const QChar ch = digits.at(i);
        const bool hex = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
            || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
            || (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
        if (!hex) {
            if (error != nullptr) {
                *error = QStringLiteral("invalid hex character(s): '%1'").arg(ch);
            }
            return {};
        }
    }
    if (digits.size() % 2 != 0) {
        if (error != nullptr) {
            *error = QStringLiteral("odd number of hex digits");
        }
        return {};
    }
    return QByteArray::fromHex(digits.toLatin1());
}

bool parseNumber(const QString &text, const QString &what, qulonglong *value, QString *error)
{
    const QString stripped = text.trimmed();
    if (stripped.isEmpty()) {
        *error = QStringLiteral("%1不能为空").arg(what);
        return false;
    }
    bool ok = false;
    qulonglong parsed = 0;
    if (stripped.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        parsed = stripped.mid(2).toULongLong(&ok, 16);
    } else {
        parsed = stripped.toULongLong(&ok, 10);
    }
    if (!ok) {
        *error = QStringLiteral("%1必须是十进制或 0x 开头的十六进制整数").arg(what);
        return false;
    }
    *value = parsed;
    return true;
}

bool sameChannels(const QVector<RttChannelInfo> &left, const QVector<RttChannelInfo> &right)
{
    if (left.size() != right.size()) {
        return false;
    }
    for (int i = 0; i < left.size(); ++i) {
        if (left.at(i).index != right.at(i).index || left.at(i).direction != right.at(i).direction
            || left.at(i).name != right.at(i).name || left.at(i).size != right.at(i).size) {
            return false;
        }
    }
    return true;
}

} // namespace

RttPane::RttPane(RttApi *api, QWidget *parent) : QWidget(parent), m_api(api)
{
    if (m_api == nullptr) {
        throw std::invalid_argument("RttPane needs an api");
    }
    buildUi();
    refreshControls(m_snapshot);
    refreshEmpty(m_snapshot);
}

void RttPane::buildUi()
{
    // -- GDB Server and scan -------------------------------------------------
    m_hostEdit = new QLineEdit(QString::fromLatin1(DefaultHost));
    m_hostEdit->setObjectName(QStringLiteral("rtt-host"));
    m_hostEdit->setMinimumWidth(120);
    m_portSpin = new QSpinBox();
    m_portSpin->setObjectName(QStringLiteral("rtt-port"));
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(DefaultPort);
    m_connectButton = new QPushButton(QStringLiteral("连接"));
    m_connectButton->setObjectName(QStringLiteral("rtt-connect"));
    m_connectButton->setToolTip(QString::fromUtf8(ServerHint));
    connect(m_connectButton, &QPushButton::clicked, this, &RttPane::onConnectClicked);
    m_disconnectButton = new QPushButton(QStringLiteral("断开"));
    m_disconnectButton->setObjectName(QStringLiteral("rtt-disconnect"));
    connect(m_disconnectButton, &QPushButton::clicked, this, &RttPane::onDisconnectClicked);

    m_scanStartEdit = new QLineEdit(QStringLiteral("0x20000000"));
    m_scanStartEdit->setObjectName(QStringLiteral("rtt-scan-start"));
    m_scanStartEdit->setMinimumWidth(100);
    connect(m_scanStartEdit, &QLineEdit::textEdited, this, &RttPane::onScanRangeEdited);
    m_scanSizeEdit = new QLineEdit(QStringLiteral("0x20000"));
    m_scanSizeEdit->setObjectName(QStringLiteral("rtt-scan-size"));
    m_scanSizeEdit->setMinimumWidth(80);
    m_scanSizeEdit->setToolTip(QStringLiteral("在目标内存里查找 RTT 控制块的范围（字节数）"));
    connect(m_scanSizeEdit, &QLineEdit::textEdited, this, &RttPane::onScanRangeEdited);
    m_scanButton = new QPushButton(QStringLiteral("扫描"));
    m_scanButton->setObjectName(QStringLiteral("rtt-scan"));
    m_scanButton->setToolTip(QStringLiteral("在目标内存里查找 SEGGER RTT 控制块"));
    connect(m_scanButton, &QPushButton::clicked, this, &RttPane::onScanClicked);
    m_streamButton = new QPushButton(QStringLiteral("开始接收"));
    m_streamButton->setObjectName(QStringLiteral("rtt-stream"));
    connect(m_streamButton, &QPushButton::clicked, this, &RttPane::onStreamClicked);

    m_scanPresetCombo = new QComboBox();
    m_scanPresetCombo->setObjectName(QStringLiteral("rtt-scan-preset"));
    m_scanPresetCombo->setToolTip(QStringLiteral("扫描范围的常见 RAM 预设；只填地址，不自动扫描"));
    m_scanPresetCombo->addItem(QStringLiteral("Cortex-M 0x20000000 / 128 KiB"),
                               QVariantList{0x20000000ULL, 0x20000});
    m_scanPresetCombo->addItem(QStringLiteral("0x10000000 / 64 KiB"),
                               QVariantList{0x10000000ULL, 0x10000});
    m_scanPresetCombo->addItem(QStringLiteral("自定义"));
    connect(m_scanPresetCombo, QOverload<int>::of(&QComboBox::activated), this,
            &RttPane::onScanPresetActivated);

    auto *connectionRow = new QHBoxLayout();
    connectionRow->addWidget(new QLabel(QStringLiteral("GDB Server")));
    connectionRow->addWidget(m_hostEdit);
    connectionRow->addWidget(new QLabel(QStringLiteral(":")));
    connectionRow->addWidget(m_portSpin);
    connectionRow->addWidget(m_connectButton);
    connectionRow->addWidget(m_disconnectButton);
    connectionRow->addSpacing(12);
    connectionRow->addWidget(new QLabel(QStringLiteral("范围")));
    connectionRow->addWidget(m_scanPresetCombo);
    connectionRow->addWidget(new QLabel(QStringLiteral("起始")));
    connectionRow->addWidget(m_scanStartEdit);
    connectionRow->addWidget(new QLabel(QStringLiteral("大小")));
    connectionRow->addWidget(m_scanSizeEdit);
    connectionRow->addWidget(m_scanButton);
    connectionRow->addWidget(m_streamButton);
    connectionRow->addStretch(1);

    m_serverHint = new QLabel(QString::fromUtf8(ServerHint));
    m_serverHint->setObjectName(QStringLiteral("rtt-server-hint"));
    m_serverHint->setWordWrap(true);
    m_serverHint->setToolTip(QString::fromUtf8(ServerHint));

    // -- status --------------------------------------------------------------
    m_statusLabel = new QLabel(stateLabel(RttState::Disconnected));
    m_statusLabel->setObjectName(QStringLiteral("rtt-status"));
    m_emptyLabel = new QLabel();
    m_emptyLabel->setObjectName(QStringLiteral("rtt-empty"));
    m_statsLabel = new QLabel();
    m_statsLabel->setObjectName(QStringLiteral("rtt-stats"));

    auto *statusRow = new QHBoxLayout();
    statusRow->addWidget(m_statusLabel);
    statusRow->addWidget(m_emptyLabel, 1);
    statusRow->addWidget(m_statsLabel);

    // -- channels ------------------------------------------------------------
    m_channelTable = new QTableWidget(0, 4);
    m_channelTable->setObjectName(QStringLiteral("rtt-channel-table"));
    m_channelTable->setHorizontalHeaderLabels({QStringLiteral("方向"), QStringLiteral("通道"),
                                               QStringLiteral("名称"),
                                               QStringLiteral("缓冲大小")});
    m_channelTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_channelTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_channelTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_channelTable->verticalHeader()->setVisible(false);
    QHeaderView *header = m_channelTable->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(2, QHeaderView::Stretch);
    header->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    connect(m_channelTable, &QTableWidget::cellClicked, this, &RttPane::onChannelClicked);

    auto *channelBox = new QWidget();
    auto *channelLayout = new QVBoxLayout(channelBox);
    channelLayout->setContentsMargins(0, 0, 0, 0);
    channelLayout->addWidget(new QLabel(QStringLiteral("RTT 通道")));
    channelLayout->addWidget(m_channelTable, 1);
    channelBox->setMinimumWidth(300);

    // -- terminal ------------------------------------------------------------
    m_displayCombo = new QComboBox();
    m_displayCombo->setObjectName(QStringLiteral("rtt-display-format"));
    m_displayCombo->addItem(QStringLiteral("文本"), QStringLiteral("text"));
    m_displayCombo->addItem(QStringLiteral("HEX"), QStringLiteral("hex"));
    connect(m_displayCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &RttPane::onDisplayChanged);

    m_channelFilterCombo = new QComboBox();
    m_channelFilterCombo->setObjectName(QStringLiteral("rtt-display-channel"));
    m_channelFilterCombo->setToolTip(
        QStringLiteral("只显示某个 up 通道；切换会重绘最近收到的数据"));
    m_channelFilterCombo->addItem(QStringLiteral("全部通道"), AllChannels);
    connect(m_channelFilterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &RttPane::onDisplayChannelChanged);

    m_timestampCheck = new QCheckBox(QStringLiteral("时间戳"));
    m_timestampCheck->setObjectName(QStringLiteral("rtt-timestamp"));
    connect(m_timestampCheck, &QCheckBox::toggled, this, &RttPane::onDisplayChanged);
    m_autoscrollCheck = new QCheckBox(QStringLiteral("自动滚动"));
    m_autoscrollCheck->setObjectName(QStringLiteral("rtt-autoscroll"));
    m_autoscrollCheck->setChecked(true);
    m_clearButton = new QPushButton(QStringLiteral("清屏"));
    m_clearButton->setObjectName(QStringLiteral("rtt-clear"));
    connect(m_clearButton, &QPushButton::clicked, this, &RttPane::onClearClicked);

    auto *optionsRow = new QHBoxLayout();
    optionsRow->addWidget(new QLabel(QStringLiteral("显示")));
    optionsRow->addWidget(m_displayCombo);
    optionsRow->addWidget(new QLabel(QStringLiteral("通道")));
    optionsRow->addWidget(m_channelFilterCombo);
    optionsRow->addWidget(m_timestampCheck);
    optionsRow->addWidget(m_autoscrollCheck);
    optionsRow->addStretch(1);
    optionsRow->addWidget(m_clearButton);

    m_terminal = new QPlainTextEdit();
    m_terminal->setObjectName(QStringLiteral("rtt-terminal"));
    m_terminal->setReadOnly(true);
    m_terminal->setMaximumBlockCount(MaxTerminalBlocks);
    m_terminal->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_terminal->setMinimumHeight(160);
    m_terminal->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_terminal->setPlaceholderText(QStringLiteral("收到的 up 通道数据会显示在这里"));

    m_sendChannelSpin = new QSpinBox();
    m_sendChannelSpin->setObjectName(QStringLiteral("rtt-send-channel"));
    m_sendChannelSpin->setRange(0, 255);
    m_sendChannelSpin->setToolTip(QStringLiteral("down 通道号（控制块里的 Down 通道）"));
    m_sendFormatCombo = new QComboBox();
    m_sendFormatCombo->setObjectName(QStringLiteral("rtt-send-format"));
    m_sendFormatCombo->addItem(QStringLiteral("文本"), QStringLiteral("text"));
    m_sendFormatCombo->addItem(QStringLiteral("HEX"), QStringLiteral("hex"));
    m_sendEdit = new QLineEdit();
    m_sendEdit->setObjectName(QStringLiteral("rtt-send-edit"));
    m_sendEdit->setPlaceholderText(QStringLiteral("要发送的文本，或 HEX（如 01 02 ff）"));
    connect(m_sendEdit, &QLineEdit::returnPressed, this, &RttPane::onSendClicked);
    m_sendButton = new QPushButton(QStringLiteral("发送"));
    m_sendButton->setObjectName(QStringLiteral("rtt-send"));
    connect(m_sendButton, &QPushButton::clicked, this, &RttPane::onSendClicked);

    auto *sendRow = new QHBoxLayout();
    sendRow->addWidget(new QLabel(QStringLiteral("发往通道")));
    sendRow->addWidget(m_sendChannelSpin);
    sendRow->addWidget(m_sendFormatCombo);
    sendRow->addWidget(m_sendEdit, 1);
    sendRow->addWidget(m_sendButton);

    auto *terminalBox = new QWidget();
    auto *terminalLayout = new QVBoxLayout(terminalBox);
    terminalLayout->setContentsMargins(0, 0, 0, 0);
    terminalLayout->addLayout(optionsRow);
    terminalLayout->addWidget(m_terminal, 1);
    terminalLayout->addLayout(sendRow);

    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->addWidget(channelBox);
    splitter->addWidget(terminalBox);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({320, 720});

    // -- notices and errors --------------------------------------------------
    m_noticeLabel = styledLabel(QString(), QString::fromLatin1(NoticeColor));
    m_noticeLabel->setObjectName(QStringLiteral("rtt-notice"));
    m_noticeLabel->hide();
    m_errorLabel = styledLabel(QString(), QString::fromLatin1(ErrorColor));
    m_errorLabel->setObjectName(QStringLiteral("rtt-error"));
    m_errorLabel->hide();
    m_noticeTimer = new QTimer(this);
    m_noticeTimer->setSingleShot(true);
    m_noticeTimer->setInterval(NoticeMs);
    connect(m_noticeTimer, &QTimer::timeout, m_noticeLabel, &QLabel::hide);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(connectionRow);
    layout->addWidget(m_serverHint);
    layout->addLayout(statusRow);
    layout->addWidget(splitter, 1);
    layout->addWidget(m_noticeLabel);
    layout->addWidget(m_errorLabel);
}

RttSnapshot RttPane::snapshot() const
{
    return m_snapshot;
}

void RttPane::rebuild()
{
    if (m_api != nullptr) {
        applySnapshot(m_api->snapshot());
    }
}

void RttPane::detachApi()
{
    m_api = nullptr;
}

// ---- slots: connection / scan ---------------------------------------------------

void RttPane::onConnectClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const QString host = m_hostEdit->text().trimmed();
    if (host.isEmpty()) {
        showError(QStringLiteral("GDB Server 地址不能为空"));
        return;
    }
    const RttRequestResult result = m_api->connect(host, m_portSpin->value());
    if (!result) {
        showError(result.message);
    }
}

void RttPane::onDisconnectClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const RttRequestResult result = m_api->disconnect();
    if (!result) {
        showError(result.message);
    }
}

void RttPane::onScanClicked()
{
    if (m_api == nullptr) {
        return;
    }
    qulonglong start = 0;
    QString error;
    if (!parseNumber(m_scanStartEdit->text(), QStringLiteral("扫描起始地址"), &start, &error)) {
        showError(error);
        return;
    }
    qulonglong size = 0;
    if (!parseNumber(m_scanSizeEdit->text(), QStringLiteral("扫描大小"), &size, &error)) {
        showError(error);
        return;
    }
    if (size == 0) {
        showError(QStringLiteral("扫描大小必须大于 0"));
        return;
    }
    if (size > static_cast<qulonglong>(MaxScanBytes)) {
        showError(QStringLiteral("扫描大小必须是 1..%1 字节的整数，收到 %2")
                      .arg(MaxScanBytes)
                      .arg(size));
        return;
    }
    const RttRequestResult result = m_api->scan(start, static_cast<int>(size));
    if (!result) {
        showError(result.message);
    }
}

void RttPane::onScanPresetActivated(int index)
{
    const QVariant data = m_scanPresetCombo->itemData(index);
    if (!data.isValid() || !data.canConvert<QVariantList>()) {
        return; // 自定义: the fields keep what they hold
    }
    const QVariantList values = data.toList();
    if (values.size() != 2) {
        return;
    }
    m_syncing = true;
    m_scanStartEdit->setText(QStringLiteral("0x")
                             + QString::number(values.at(0).toULongLong(), 16).toUpper());
    m_scanSizeEdit->setText(QStringLiteral("0x")
                            + QString::number(values.at(1).toULongLong(), 16).toUpper());
    m_syncing = false;
}

void RttPane::onScanRangeEdited()
{
    if (m_syncing) {
        return;
    }
    syncScanPreset();
}

void RttPane::syncScanPreset()
{
    qulonglong start = 0;
    qulonglong size = 0;
    QString ignored;
    const bool startOk =
        parseNumber(m_scanStartEdit->text(), QString(), &start, &ignored);
    const bool sizeOk = parseNumber(m_scanSizeEdit->text(), QString(), &size, &ignored);
    int index = 2; // 自定义
    if (startOk && sizeOk) {
        if (start == 0x20000000ULL && size == 0x20000ULL) {
            index = 0;
        } else if (start == 0x10000000ULL && size == 0x10000ULL) {
            index = 1;
        }
    }
    const QSignalBlocker blocker(m_scanPresetCombo);
    m_scanPresetCombo->setCurrentIndex(index);
}

void RttPane::onStreamClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const RttRequestResult result =
        m_snapshot.streaming ? m_api->stopStreaming() : m_api->startStreaming();
    if (!result) {
        showError(result.message);
    }
}

// ---- slots: terminal / send -----------------------------------------------------

void RttPane::onDisplayChanged()
{
    // Text/hex and timestamps change how every line looks; redraw from history.
    redrawTerminal();
}

void RttPane::onDisplayChannelChanged()
{
    if (m_syncing) {
        return;
    }
    const QVariant data = m_channelFilterCombo->currentData();
    const int channel = data.isValid() ? data.toInt() : AllChannels;
    m_desiredDisplayChannel = channel;
    m_displayChannel = channel;
    redrawTerminal();
}

void RttPane::onClearClicked()
{
    m_history.clear();
    m_historyBytes = 0;
    m_historyTrimNoted = false;
    clearTerminal();
}

void RttPane::onSendClicked()
{
    if (m_api == nullptr) {
        return;
    }
    QByteArray data;
    if (m_sendFormatCombo->currentData().toString() == QLatin1String("hex")) {
        QString error;
        data = parseHexText(m_sendEdit->text(), &error);
        if (!error.isEmpty()) {
            showError(QStringLiteral("发送失败：%1").arg(error));
            return;
        }
    } else {
        data = m_sendEdit->text().toUtf8();
    }
    if (data.isEmpty()) {
        showError(QStringLiteral("发送失败：发送内容不能为空"));
        return;
    }
    const RttRequestResult result = m_api->write(m_sendChannelSpin->value(), data);
    if (!result) {
        showError(QStringLiteral("发送失败：%1").arg(result.message));
    }
}

void RttPane::onChannelClicked(int row, int column)
{
    Q_UNUSED(column);
    QTableWidgetItem *item = m_channelTable->item(row, 0);
    if (item == nullptr) {
        return;
    }
    const QVariantList payload = item->data(Qt::UserRole).toList();
    if (payload.size() == 2 && payload.at(0).toString() == QLatin1String("down")) {
        m_sendChannelSpin->setValue(payload.at(1).toInt());
    }
}

// ---- bridge events (GUI thread) -------------------------------------------------

void RttPane::applySnapshot(const RttSnapshot &snapshot)
{
    m_snapshot = snapshot;
    m_statusLabel->setText(stateLabel(snapshot.state));
    m_statusLabel->setStyleSheet(
        QStringLiteral("QLabel { background-color: %1; color: white; border-radius: 6px;"
                       " padding: 2px 8px; }")
            .arg(stateColor(snapshot.state)));
    m_statsLabel->setText(QStringLiteral("接收 %1 B · 发送 %2 B · 轮询 %3 次")
                              .arg(snapshot.rxBytes)
                              .arg(snapshot.txBytes)
                              .arg(snapshot.polls));
    if (!sameChannels(snapshot.upChannels, m_shownUp)
        || !sameChannels(snapshot.downChannels, m_shownDown)) {
        m_shownUp = snapshot.upChannels;
        m_shownDown = snapshot.downChannels;
        rebuildChannelTable(snapshot);
    }
    refreshControls(snapshot);
    refreshEmpty(snapshot);
    if (snapshot.hasError) {
        showError(snapshot.error, true);
    } else if (m_errorFromSnapshot) {
        m_errorLabel->hide();
        m_errorLabel->clear();
        m_errorFromSnapshot = false;
    }
}

void RttPane::applyStats(const RttSnapshot &snapshot)
{
    // Counters-only updates still carry the whole snapshot: draw it like one.
    applySnapshot(snapshot);
}

void RttPane::applyData(const RttDataEvent &event)
{
    if (event.data.isEmpty()) {
        return;
    }
    remember(event);
    if (!accepts(event.channel)) {
        return;
    }
    renderEvent(event.channel, event.timestampNs, event.data, true);
    scrollToEnd();
}

void RttPane::applyLog(const RttLogEvent &event)
{
    if (event.level == QLatin1String("error")) {
        showError(event.message);
    } else {
        showNotice(event.message);
    }
}

void RttPane::showOverflow(int dropped)
{
    showNotice(QStringLiteral("界面队列溢出，已丢弃 %1 个显示事件（接收计数仍然准确）")
                   .arg(dropped));
}

// ---- terminal history -----------------------------------------------------------

bool RttPane::accepts(int channel) const
{
    return m_displayChannel == AllChannels || channel == m_displayChannel;
}

void RttPane::remember(const RttDataEvent &event)
{
    m_history.push_back(HistoryEntry{event.channel, event.timestampNs, event.data});
    m_historyBytes += event.data.size();
    bool trimmed = false;
    while (m_history.size() > 1
           && (static_cast<int>(m_history.size()) > MaxHistoryEvents
               || m_historyBytes > MaxHistoryBytes)) {
        m_historyBytes -= m_history.front().data.size();
        m_history.pop_front();
        trimmed = true;
    }
    if (trimmed && !m_historyTrimNoted) {
        m_historyTrimNoted = true;
        showNotice(QStringLiteral("显示历史超过上限（%1 条 / %2 KiB），已丢弃最早的数据"
                                  "（只影响显示，不影响接收计数）")
                       .arg(MaxHistoryEvents)
                       .arg(MaxHistoryBytes / 1024));
    }
}

int RttPane::renderedSize(const HistoryEntry &entry) const
{
    int size = m_displayCombo->currentData().toString() == QLatin1String("hex")
        ? static_cast<int>(entry.data.size()) * 3 + 1
        : static_cast<int>(entry.data.size());
    if (m_timestampCheck->isChecked()) {
        size += 16;
    }
    return size;
}

void RttPane::redrawTerminal()
{
    clearTerminal();
    QVector<HistoryEntry> entries;
    for (const HistoryEntry &entry : m_history) {
        if (accepts(entry.channel)) {
            entries.append(entry);
        }
    }
    if (entries.isEmpty()) {
        return;
    }
    QVector<int> selected;
    int used = 0;
    for (int i = entries.size() - 1; i >= 0; --i) {
        const int size = renderedSize(entries.at(i));
        if (!selected.isEmpty() && used + size > MaxTerminalChars) {
            break;
        }
        selected.append(i);
        used += size;
        if (used >= MaxTerminalChars) {
            break;
        }
    }
    for (int i = selected.size() - 1; i >= 0; --i) {
        const HistoryEntry &entry = entries.at(selected.at(i));
        renderEvent(entry.channel, entry.timestampNs, entry.data, false);
    }
    scrollToEnd();
}

// ---- terminal helpers -----------------------------------------------------------

void RttPane::makeRoom(int incoming)
{
    if (m_terminal->document()->characterCount() + incoming <= MaxTerminalChars) {
        return;
    }
    clearTerminal();
    showNotice(QStringLiteral("终端内容过多，已清空旧内容（只影响显示，不影响接收计数）"));
}

void RttPane::renderEvent(int channel, qint64 timestampNs, const QByteArray &data, bool makeRoom)
{
    if (m_displayCombo->currentData().toString() == QLatin1String("hex")) {
        QString text = QString::fromLatin1(formatHex(data));
        if (m_timestampCheck->isChecked()) {
            text.prepend(timestampPrefix(timestampNs));
        }
        if (makeRoom) {
            this->makeRoom(text.size());
        }
        m_terminal->appendPlainText(text);
        m_atLineStart = true;
        return;
    }
    const QString text = decodeIncremental(channel, data);
    if (text.isEmpty()) {
        return;
    }
    if (makeRoom) {
        this->makeRoom(text.size());
    }
    insertStreamText(text, timestampNs);
}

QString RttPane::decodeIncremental(int channel, const QByteArray &data)
{
    QByteArray &pending = m_pendingDecode[channel];
    pending.append(data);
    int cut = pending.size();
    int index = pending.size() - 1;
    while (index >= 0 && (static_cast<unsigned char>(pending.at(index)) & 0xC0) == 0x80) {
        --index;
    }
    if (index >= 0) {
        const unsigned char lead = static_cast<unsigned char>(pending.at(index));
        int needed = 1;
        if ((lead & 0xE0) == 0xC0) {
            needed = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            needed = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            needed = 4;
        }
        const int have = pending.size() - index;
        if (have < needed) {
            cut = index;
        }
    }
    const QByteArray complete = pending.left(cut);
    pending = pending.mid(cut);
    return QString::fromUtf8(complete);
}

void RttPane::insertStreamText(const QString &text, qint64 timestampNs)
{
    QTextCursor cursor = m_terminal->textCursor();
    cursor.movePosition(QTextCursor::End);
    if (m_atLineStart && m_timestampCheck->isChecked()) {
        cursor.insertText(timestampPrefix(timestampNs));
    }
    cursor.insertText(text);
    m_atLineStart = text.endsWith(QLatin1Char('\n'));
}

void RttPane::scrollToEnd()
{
    if (!m_autoscrollCheck->isChecked()) {
        return;
    }
    QScrollBar *bar = m_terminal->verticalScrollBar();
    bar->setValue(bar->maximum());
}

void RttPane::clearTerminal()
{
    m_terminal->clear();
    m_pendingDecode.clear();
    m_atLineStart = true;
}

// ---- status / channel table -----------------------------------------------------

void RttPane::refreshControls(const RttSnapshot &snapshot)
{
    const bool busy = snapshot.state == RttState::Connecting
        || snapshot.state == RttState::Scanning;
    m_connectButton->setEnabled(!snapshot.connected && !busy);
    m_disconnectButton->setEnabled(snapshot.connected || busy);
    m_scanButton->setEnabled(snapshot.connected && !busy);
    m_streamButton->setEnabled(snapshot.streaming
                               || (snapshot.connected && !snapshot.upChannels.isEmpty()));
    m_streamButton->setText(snapshot.streaming ? QStringLiteral("停止接收")
                                               : QStringLiteral("开始接收"));
    m_sendButton->setEnabled(snapshot.connected && !snapshot.downChannels.isEmpty());
    m_sendChannelSpin->setEnabled(!snapshot.downChannels.isEmpty());
}

void RttPane::refreshEmpty(const RttSnapshot &snapshot)
{
    if (!snapshot.upChannels.isEmpty() || !snapshot.downChannels.isEmpty()) {
        m_emptyLabel->hide();
        return;
    }
    if (snapshot.connected) {
        m_emptyLabel->setText(QStringLiteral("已连接，但还没有通道：点「扫描」查找 RTT 控制块。"));
    } else if (snapshot.state == RttState::Error) {
        m_emptyLabel->setText(QStringLiteral("连接或扫描失败，详见下方错误。"));
    } else {
        m_emptyLabel->setText(QStringLiteral("未连接：填写 GDB Server 地址后点「连接」。"));
    }
    m_emptyLabel->show();
}

void RttPane::rebuildChannelTable(const RttSnapshot &snapshot)
{
    m_channelTable->setRowCount(0);
    for (const RttChannelInfo &info : snapshot.channels()) {
        const int row = m_channelTable->rowCount();
        m_channelTable->insertRow(row);
        auto *direction = new QTableWidgetItem(info.isUp() ? QStringLiteral("上行")
                                                           : QStringLiteral("下行"));
        direction->setData(Qt::UserRole, QVariantList{info.direction, info.index});
        auto *index = new QTableWidgetItem(QString::number(info.index));
        auto *name = new QTableWidgetItem(info.name.isEmpty() ? QStringLiteral("（未命名）")
                                                             : info.name);
        auto *size = new QTableWidgetItem(QString::number(info.size));
        index->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        size->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_channelTable->setItem(row, 0, direction);
        m_channelTable->setItem(row, 1, index);
        m_channelTable->setItem(row, 2, name);
        m_channelTable->setItem(row, 3, size);
    }
    syncDisplayChannels(snapshot);

    const QSignalBlocker blocker(m_sendChannelSpin);
    if (snapshot.downChannels.isEmpty()) {
        m_sendChannelSpin->setValue(0);
    } else {
        const int current = m_sendChannelSpin->value();
        bool present = false;
        for (const RttChannelInfo &info : snapshot.downChannels) {
            if (info.index == current) {
                present = true;
                break;
            }
        }
        if (!present) {
            m_sendChannelSpin->setValue(snapshot.downChannels.first().index);
        }
    }
}

void RttPane::syncDisplayChannels(const RttSnapshot &snapshot)
{
    const int previous = m_displayChannel;
    if (!snapshot.upChannels.isEmpty()) {
        bool desiredPresent = false;
        for (const RttChannelInfo &info : snapshot.upChannels) {
            if (info.index == m_desiredDisplayChannel) {
                desiredPresent = true;
                break;
            }
        }
        if (desiredPresent) {
            m_displayChannel = m_desiredDisplayChannel;
        } else {
            // The user's channel is gone from a known channel list: show all.
            m_displayChannel = AllChannels;
            m_desiredDisplayChannel = AllChannels;
        }
    } else {
        // Not scanned / scanning: no evidence the remembered channel is gone.
        m_displayChannel = AllChannels;
    }

    {
        const QSignalBlocker blocker(m_channelFilterCombo);
        m_channelFilterCombo->clear();
        m_channelFilterCombo->addItem(QStringLiteral("全部通道"), AllChannels);
        for (const RttChannelInfo &info : snapshot.upChannels) {
            const QString name = info.name.isEmpty() ? QStringLiteral("（未命名）") : info.name;
            m_channelFilterCombo->addItem(
                QStringLiteral("通道 %1 · %2").arg(info.index).arg(name), info.index);
        }
        const int index = m_channelFilterCombo->findData(m_displayChannel);
        m_channelFilterCombo->setCurrentIndex(std::max(0, index));
    }
    if (m_displayChannel != previous) {
        redrawTerminal();
    }
}

// ---- messages -------------------------------------------------------------------

void RttPane::showError(const QString &message, bool fromSnapshot)
{
    m_errorFromSnapshot = fromSnapshot;
    m_errorLabel->setText(message);
    m_errorLabel->setToolTip(message);
    m_errorLabel->show();
}

void RttPane::showNotice(const QString &message)
{
    m_noticeLabel->setText(message);
    m_noticeLabel->setToolTip(message);
    m_noticeLabel->show();
    m_noticeTimer->start();
}

} // namespace egt::rtt
