#include "presentation/DebugPane.h"

#include "core/Settings.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDateTime>
#include <QFontDatabase>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>

namespace egt::debug {

namespace {

constexpr char ServerHint[] =
    "支持 pyOCD gdbserver、OpenOCD、J-Link GDB Server；"
    "CMSIS-DAP 板子可先用 pyocd gdbserver 暴露成 127.0.0.1:3333，再连接本工具。";

constexpr char ErrorColor[] = "#cf222e";
constexpr char NoticeColor[] = "#9a6700";

QString stateLabel(DebugState state)
{
    switch (state) {
    case DebugState::Disconnected:
        return QStringLiteral("未连接");
    case DebugState::Connecting:
        return QStringLiteral("连接中…");
    case DebugState::Halted:
        return QStringLiteral("已暂停");
    case DebugState::Running:
        return QStringLiteral("运行中");
    case DebugState::Error:
        return QStringLiteral("出错");
    }
    return QStringLiteral("未连接");
}

QString stateColor(DebugState state)
{
    switch (state) {
    case DebugState::Disconnected:
        return QStringLiteral("#6e7781");
    case DebugState::Connecting:
        return QStringLiteral("#9a6700");
    case DebugState::Halted:
        return QStringLiteral("#1a7f37");
    case DebugState::Running:
        return QStringLiteral("#0969da");
    case DebugState::Error:
        return QStringLiteral("#cf222e");
    }
    return QStringLiteral("#6e7781");
}

QString registerValueText(std::optional<quint32> value)
{
    if (!value.has_value()) {
        return QStringLiteral("—");
    }
    return QStringLiteral("0x%1")
        .arg(QString::number(*value, 16).rightJustified(8, QLatin1Char('0')).toUpper());
}

QString timestampText(qint64 timestampNs)
{
    const QDateTime moment = QDateTime::fromMSecsSinceEpoch(timestampNs / 1000000);
    return moment.toString(QStringLiteral("HH:mm:ss.zzz"));
}

QString levelText(const QString &level)
{
    if (level == QLatin1String("error")) {
        return QStringLiteral("错误");
    }
    if (level == QLatin1String("warning")) {
        return QStringLiteral("警告");
    }
    return QStringLiteral("信息");
}

QLabel *styledLabel(const QString &text, const QString &color)
{
    auto *label = new QLabel(text);
    label->setWordWrap(true);
    label->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
    return label;
}

QFont fixedFont()
{
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
}

} // namespace

DebugPane::DebugPane(DebugApi *api, Settings *settings, QWidget *parent)
    : QWidget(parent), m_api(api), m_settings(settings)
{
    if (m_api == nullptr) {
        throw std::invalid_argument("DebugPane needs an api");
    }
    buildUi();
    loadSettings();
    refreshControls();
    applySnapshot(m_snapshot);
}

void DebugPane::buildUi()
{
    // -- GDB Server ----------------------------------------------------------
    m_hostEdit = new QLineEdit(QString::fromLatin1(DefaultHost), this);
    m_hostEdit->setObjectName(QStringLiteral("debug-host"));
    m_hostEdit->setMinimumWidth(130);
    m_portSpin = new QSpinBox(this);
    m_portSpin->setObjectName(QStringLiteral("debug-port"));
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(DefaultPort);
    m_connectButton = new QPushButton(QStringLiteral("连接"), this);
    m_connectButton->setObjectName(QStringLiteral("debug-connect"));
    m_connectButton->setToolTip(QString::fromUtf8(ServerHint));
    m_disconnectButton = new QPushButton(QStringLiteral("断开"), this);
    m_disconnectButton->setObjectName(QStringLiteral("debug-disconnect"));
    m_statusLabel = new QLabel(QStringLiteral("未连接"), this);
    m_statusLabel->setObjectName(QStringLiteral("debug-status"));
    m_statusLabel->setMinimumWidth(260);

    connect(m_connectButton, &QPushButton::clicked, this, &DebugPane::onConnectClicked);
    connect(m_disconnectButton, &QPushButton::clicked, this, &DebugPane::onDisconnectClicked);

    auto *connectionRow = new QHBoxLayout();
    connectionRow->addWidget(new QLabel(QStringLiteral("GDB Server"), this));
    connectionRow->addWidget(m_hostEdit);
    connectionRow->addWidget(new QLabel(QStringLiteral(":"), this));
    connectionRow->addWidget(m_portSpin);
    connectionRow->addWidget(m_connectButton);
    connectionRow->addWidget(m_disconnectButton);
    connectionRow->addSpacing(16);
    connectionRow->addWidget(m_statusLabel, 1);

    m_hintLabel = new QLabel(QString::fromUtf8(ServerHint), this);
    m_hintLabel->setObjectName(QStringLiteral("debug-server-hint"));
    m_hintLabel->setWordWrap(true);

    // -- execution controls ---------------------------------------------------
    m_haltButton = new QPushButton(QStringLiteral("暂停"), this);
    m_haltButton->setObjectName(QStringLiteral("debug-halt"));
    m_haltButton->setToolTip(QStringLiteral("向运行中的目标发送 0x03 中断，等待停止回复"));
    m_resumeButton = new QPushButton(QStringLiteral("继续"), this);
    m_resumeButton->setObjectName(QStringLiteral("debug-resume"));
    m_resumeButton->setToolTip(QStringLiteral("vCont;c（不支持时退回 c）"));
    m_stepButton = new QPushButton(QStringLiteral("单步"), this);
    m_stepButton->setObjectName(QStringLiteral("debug-step"));
    m_stepButton->setToolTip(QStringLiteral("vCont;s（不支持时退回 s）"));
    m_resetButton = new QPushButton(QStringLiteral("复位"), this);
    m_resetButton->setObjectName(QStringLiteral("debug-reset"));
    m_resetButton->setToolTip(QStringLiteral("R00；服务器拒绝时退回 monitor reset halt"));
    m_refreshRegistersButton = new QPushButton(QStringLiteral("刷新寄存器"), this);
    m_refreshRegistersButton->setObjectName(QStringLiteral("debug-refresh-registers"));

    connect(m_haltButton, &QPushButton::clicked, this, &DebugPane::onHaltClicked);
    connect(m_resumeButton, &QPushButton::clicked, this, &DebugPane::onResumeClicked);
    connect(m_stepButton, &QPushButton::clicked, this, &DebugPane::onStepClicked);
    connect(m_resetButton, &QPushButton::clicked, this, &DebugPane::onResetClicked);
    connect(m_refreshRegistersButton, &QPushButton::clicked, this,
            &DebugPane::onRefreshRegistersClicked);

    auto *controlRow = new QHBoxLayout();
    controlRow->addWidget(m_haltButton);
    controlRow->addWidget(m_resumeButton);
    controlRow->addWidget(m_stepButton);
    controlRow->addWidget(m_resetButton);
    controlRow->addSpacing(16);
    controlRow->addWidget(m_refreshRegistersButton);
    controlRow->addStretch(1);

    // -- registers ------------------------------------------------------------
    auto *registerGroup = new QGroupBox(QStringLiteral("寄存器"), this);
    m_registerTable = new QTableWidget(CortexMRegisterCount, 2, registerGroup);
    m_registerTable->setObjectName(QStringLiteral("debug-register-table"));
    m_registerTable->setHorizontalHeaderLabels(
        {QStringLiteral("寄存器"), QStringLiteral("值")});
    m_registerTable->verticalHeader()->setVisible(false);
    m_registerTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_registerTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_registerTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_registerTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_registerTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_registerTable->setMinimumWidth(230);
    auto *registerLayout = new QVBoxLayout(registerGroup);
    registerLayout->addWidget(m_registerTable);

    // -- memory ---------------------------------------------------------------
    auto *memoryGroup = new QGroupBox(QStringLiteral("内存"), this);
    m_memoryAddressEdit = new QLineEdit(QStringLiteral("0x20000000"), memoryGroup);
    m_memoryAddressEdit->setObjectName(QStringLiteral("debug-memory-address"));
    m_memoryAddressEdit->setMinimumWidth(110);
    m_memoryLengthSpin = new QSpinBox(memoryGroup);
    m_memoryLengthSpin->setObjectName(QStringLiteral("debug-memory-length"));
    m_memoryLengthSpin->setRange(1, MaxMemoryBytes);
    m_memoryLengthSpin->setValue(DefaultMemoryLength);
    m_memoryLengthSpin->setSuffix(QStringLiteral(" 字节"));
    m_readMemoryButton = new QPushButton(QStringLiteral("读取"), memoryGroup);
    m_readMemoryButton->setObjectName(QStringLiteral("debug-memory-read"));
    m_memoryWriteEdit = new QLineEdit(memoryGroup);
    m_memoryWriteEdit->setObjectName(QStringLiteral("debug-memory-write"));
    m_memoryWriteEdit->setPlaceholderText(QStringLiteral("要写入的十六进制数据，例如 DE AD BE EF"));
    m_writeMemoryButton = new QPushButton(QStringLiteral("写入"), memoryGroup);
    m_writeMemoryButton->setObjectName(QStringLiteral("debug-memory-write-button"));
    m_memoryDisplay = new QPlainTextEdit(memoryGroup);
    m_memoryDisplay->setObjectName(QStringLiteral("debug-memory-display"));
    m_memoryDisplay->setReadOnly(true);
    m_memoryDisplay->setFont(fixedFont());
    m_memoryDisplay->setMinimumHeight(110);

    connect(m_readMemoryButton, &QPushButton::clicked, this, &DebugPane::onReadMemoryClicked);
    connect(m_writeMemoryButton, &QPushButton::clicked, this, &DebugPane::onWriteMemoryClicked);

    auto *memoryRow = new QHBoxLayout();
    memoryRow->addWidget(new QLabel(QStringLiteral("地址"), memoryGroup));
    memoryRow->addWidget(m_memoryAddressEdit);
    memoryRow->addWidget(new QLabel(QStringLiteral("长度"), memoryGroup));
    memoryRow->addWidget(m_memoryLengthSpin);
    memoryRow->addWidget(m_readMemoryButton);
    memoryRow->addStretch(1);
    auto *memoryWriteRow = new QHBoxLayout();
    memoryWriteRow->addWidget(new QLabel(QStringLiteral("写入"), memoryGroup));
    memoryWriteRow->addWidget(m_memoryWriteEdit, 1);
    memoryWriteRow->addWidget(m_writeMemoryButton);
    auto *memoryLayout = new QVBoxLayout(memoryGroup);
    memoryLayout->addLayout(memoryRow);
    memoryLayout->addWidget(m_memoryDisplay);
    memoryLayout->addLayout(memoryWriteRow);

    // -- breakpoints ----------------------------------------------------------
    auto *breakpointGroup = new QGroupBox(QStringLiteral("断点"), this);
    m_breakpointAddressEdit = new QLineEdit(QStringLiteral("0x20000000"), breakpointGroup);
    m_breakpointAddressEdit->setObjectName(QStringLiteral("debug-breakpoint-address"));
    m_breakpointAddressEdit->setMinimumWidth(110);
    m_breakpointTypeCombo = new QComboBox(breakpointGroup);
    m_breakpointTypeCombo->setObjectName(QStringLiteral("debug-breakpoint-type"));
    m_breakpointTypeCombo->addItem(QStringLiteral("软件断点（Z0/z0）"), false);
    m_breakpointTypeCombo->addItem(QStringLiteral("硬件断点（Z1/z1）"), true);
    m_breakpointTypeCombo->setCurrentIndex(1);
    m_addBreakpointButton = new QPushButton(QStringLiteral("添加"), breakpointGroup);
    m_addBreakpointButton->setObjectName(QStringLiteral("debug-breakpoint-add"));
    m_removeBreakpointButton = new QPushButton(QStringLiteral("移除"), breakpointGroup);
    m_removeBreakpointButton->setObjectName(QStringLiteral("debug-breakpoint-remove"));
    m_breakpointTable = new QTableWidget(0, 2, breakpointGroup);
    m_breakpointTable->setObjectName(QStringLiteral("debug-breakpoint-table"));
    m_breakpointTable->setHorizontalHeaderLabels(
        {QStringLiteral("地址"), QStringLiteral("类型")});
    m_breakpointTable->verticalHeader()->setVisible(false);
    m_breakpointTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_breakpointTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_breakpointTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_breakpointTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_breakpointTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_breakpointTable->setMinimumHeight(90);

    connect(m_addBreakpointButton, &QPushButton::clicked, this,
            &DebugPane::onAddBreakpointClicked);
    connect(m_removeBreakpointButton, &QPushButton::clicked, this,
            &DebugPane::onRemoveBreakpointClicked);
    connect(m_breakpointTable, &QTableWidget::itemSelectionChanged, this,
            &DebugPane::onBreakpointSelectionChanged);

    auto *breakpointRow = new QHBoxLayout();
    breakpointRow->addWidget(new QLabel(QStringLiteral("地址"), breakpointGroup));
    breakpointRow->addWidget(m_breakpointAddressEdit);
    breakpointRow->addWidget(m_breakpointTypeCombo);
    breakpointRow->addWidget(m_addBreakpointButton);
    breakpointRow->addWidget(m_removeBreakpointButton);
    breakpointRow->addStretch(1);
    auto *breakpointLayout = new QVBoxLayout(breakpointGroup);
    breakpointLayout->addLayout(breakpointRow);
    breakpointLayout->addWidget(m_breakpointTable);

    // -- ELF symbols and source locations -------------------------------------
    auto *symbolGroup = new QGroupBox(QStringLiteral("ELF 与符号"), this);
    m_elfPathEdit = new QLineEdit(symbolGroup);
    m_elfPathEdit->setObjectName(QStringLiteral("debug-elf-path"));
    m_elfPathEdit->setPlaceholderText(
        QStringLiteral("固件 ELF 路径，例如 build/zephyr/zephyr.elf"));
    m_elfPathEdit->setMinimumWidth(260);
    m_loadElfButton = new QPushButton(QStringLiteral("加载 ELF"), symbolGroup);
    m_loadElfButton->setObjectName(QStringLiteral("debug-elf-load"));
    m_loadElfButton->setToolTip(
        QStringLiteral("只在点击时读取该文件；解析 .symtab/.dynsym，不解析完整 DWARF"));
    m_clearElfButton = new QPushButton(QStringLiteral("清除符号"), symbolGroup);
    m_clearElfButton->setObjectName(QStringLiteral("debug-elf-clear"));
    m_addr2linePathEdit = new QLineEdit(QStringLiteral("addr2line"), symbolGroup);
    m_addr2linePathEdit->setObjectName(QStringLiteral("debug-addr2line-path"));
    m_addr2linePathEdit->setToolTip(
        QStringLiteral("外部 addr2line 可执行文件；留空时使用 PATH 里的 addr2line"));
    m_addr2linePathEdit->setMinimumWidth(180);
    m_symbolStatusLabel = new QLabel(
        QStringLiteral("未加载 ELF：加载后可搜索符号、按符号设断点、显示 PC 源码位置"), symbolGroup);
    m_symbolStatusLabel->setObjectName(QStringLiteral("debug-elf-status"));
    m_symbolStatusLabel->setWordWrap(true);

    connect(m_loadElfButton, &QPushButton::clicked, this, &DebugPane::onLoadElfClicked);
    connect(m_clearElfButton, &QPushButton::clicked, this, &DebugPane::onClearElfClicked);

    m_symbolSearchEdit = new QLineEdit(symbolGroup);
    m_symbolSearchEdit->setObjectName(QStringLiteral("debug-symbol-search"));
    m_symbolSearchEdit->setPlaceholderText(QStringLiteral("按名称过滤符号（不区分大小写）"));
    m_symbolSearchButton = new QPushButton(QStringLiteral("搜索"), symbolGroup);
    m_symbolSearchButton->setObjectName(QStringLiteral("debug-symbol-search-button"));
    m_symbolBreakpointButton = new QPushButton(QStringLiteral("在符号处设断点"), symbolGroup);
    m_symbolBreakpointButton->setObjectName(QStringLiteral("debug-symbol-breakpoint"));
    m_symbolBreakpointButton->setToolTip(
        QStringLiteral("把选中符号的地址（清除 Thumb 位）交给现有的断点路径"));
    connect(m_symbolSearchButton, &QPushButton::clicked, this,
            &DebugPane::onSymbolSearchClicked);
    connect(m_symbolSearchEdit, &QLineEdit::returnPressed, this,
            &DebugPane::onSymbolSearchClicked);
    connect(m_symbolBreakpointButton, &QPushButton::clicked, this,
            &DebugPane::onSymbolBreakpointClicked);

    m_symbolTable = new QTableWidget(0, 6, symbolGroup);
    m_symbolTable->setObjectName(QStringLiteral("debug-symbol-table"));
    m_symbolTable->setHorizontalHeaderLabels({QStringLiteral("符号"),
                                              QStringLiteral("地址"),
                                              QStringLiteral("大小"),
                                              QStringLiteral("类型"),
                                              QStringLiteral("绑定"),
                                              QStringLiteral("节")});
    m_symbolTable->verticalHeader()->setVisible(false);
    m_symbolTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_symbolTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_symbolTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_symbolTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_symbolTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_symbolTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_symbolTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_symbolTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_symbolTable->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    m_symbolTable->setMinimumHeight(110);
    connect(m_symbolTable, &QTableWidget::itemSelectionChanged, this,
            &DebugPane::onSymbolSelectionChanged);

    auto *elfRow = new QHBoxLayout();
    elfRow->addWidget(new QLabel(QStringLiteral("ELF"), symbolGroup));
    elfRow->addWidget(m_elfPathEdit, 1);
    elfRow->addWidget(m_loadElfButton);
    elfRow->addWidget(m_clearElfButton);
    auto *toolRow = new QHBoxLayout();
    toolRow->addWidget(new QLabel(QStringLiteral("addr2line"), symbolGroup));
    toolRow->addWidget(m_addr2linePathEdit, 1);
    auto *searchRow = new QHBoxLayout();
    searchRow->addWidget(new QLabel(QStringLiteral("符号"), symbolGroup));
    searchRow->addWidget(m_symbolSearchEdit, 1);
    searchRow->addWidget(m_symbolSearchButton);
    searchRow->addWidget(m_symbolBreakpointButton);
    auto *symbolLayout = new QVBoxLayout(symbolGroup);
    symbolLayout->addLayout(elfRow);
    symbolLayout->addLayout(toolRow);
    symbolLayout->addWidget(m_symbolStatusLabel);
    symbolLayout->addLayout(searchRow);
    symbolLayout->addWidget(m_symbolTable);

    // -- monitor and log ------------------------------------------------------
    auto *monitorGroup = new QGroupBox(QStringLiteral("monitor 与日志"), this);
    m_monitorCommandEdit = new QLineEdit(QStringLiteral("reset halt"), monitorGroup);
    m_monitorCommandEdit->setObjectName(QStringLiteral("debug-monitor-command"));
    m_monitorCommandEdit->setPlaceholderText(
        QStringLiteral("qRcmd 命令，例如 reset halt / reg pc / help"));
    m_monitorSendButton = new QPushButton(QStringLiteral("发送"), monitorGroup);
    m_monitorSendButton->setObjectName(QStringLiteral("debug-monitor-send"));
    m_log = new QPlainTextEdit(monitorGroup);
    m_log->setObjectName(QStringLiteral("debug-log"));
    m_log->setReadOnly(true);
    m_log->setFont(fixedFont());
    m_log->setMaximumBlockCount(LogBlockLimit);
    m_log->setMinimumHeight(120);

    connect(m_monitorSendButton, &QPushButton::clicked, this,
            &DebugPane::onMonitorSendClicked);

    auto *monitorRow = new QHBoxLayout();
    monitorRow->addWidget(new QLabel(QStringLiteral("命令"), monitorGroup));
    monitorRow->addWidget(m_monitorCommandEdit, 1);
    monitorRow->addWidget(m_monitorSendButton);
    auto *monitorLayout = new QVBoxLayout(monitorGroup);
    monitorLayout->addLayout(monitorRow);
    monitorLayout->addWidget(m_log);

    // -- assembly -------------------------------------------------------------
    m_pcLabel = new QLabel(QStringLiteral("PC：（连接并暂停后显示）"), this);
    m_pcLabel->setObjectName(QStringLiteral("debug-pc"));
    m_pcLabel->setWordWrap(true);
    m_pcLabel->setFont(fixedFont());
    m_pcLabel->setMinimumWidth(260);

    auto *actionsSplit = new QSplitter(Qt::Vertical, this);
    actionsSplit->addWidget(symbolGroup);
    actionsSplit->addWidget(memoryGroup);
    actionsSplit->addWidget(breakpointGroup);
    actionsSplit->addWidget(monitorGroup);
    actionsSplit->setStretchFactor(0, 3);
    actionsSplit->setStretchFactor(1, 2);
    actionsSplit->setStretchFactor(2, 1);
    actionsSplit->setStretchFactor(3, 2);

    auto *split = new QSplitter(Qt::Horizontal, this);
    split->addWidget(registerGroup);
    split->addWidget(actionsSplit);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 3);

    m_errorLabel = styledLabel(QString(), QString::fromLatin1(ErrorColor));
    m_errorLabel->setObjectName(QStringLiteral("debug-error"));
    m_errorLabel->hide();
    m_noticeLabel = styledLabel(QString(), QString::fromLatin1(NoticeColor));
    m_noticeLabel->setObjectName(QStringLiteral("debug-notice"));
    m_noticeLabel->hide();
    m_noticeTimer = new QTimer(this);
    m_noticeTimer->setSingleShot(true);
    m_noticeTimer->setInterval(NoticeMs);
    connect(m_noticeTimer, &QTimer::timeout, this, [this]() { m_noticeLabel->hide(); });

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(connectionRow);
    layout->addWidget(m_hintLabel);
    layout->addLayout(controlRow);
    layout->addWidget(m_pcLabel);
    layout->addWidget(split, 1);
    layout->addWidget(m_errorLabel);
    layout->addWidget(m_noticeLabel);
}

void DebugPane::loadSettings()
{
    if (m_settings == nullptr) {
        return;
    }
    m_hostEdit->setText(
        m_settings->stringValue(QStringLiteral("debug/host"), QString::fromLatin1(DefaultHost)));
    const int port = m_settings->intValue(QStringLiteral("debug/port"), DefaultPort);
    if (port >= 1 && port <= 65535) {
        m_portSpin->setValue(port);
    }
    m_memoryAddressEdit->setText(m_settings->stringValue(
        QStringLiteral("debug/memoryAddress"), QStringLiteral("0x20000000")));
    const int length =
        m_settings->intValue(QStringLiteral("debug/memoryLength"), DefaultMemoryLength);
    if (length >= 1 && length <= MaxMemoryBytes) {
        m_memoryLengthSpin->setValue(length);
    }
    m_breakpointAddressEdit->setText(m_settings->stringValue(
        QStringLiteral("debug/breakpointAddress"), QStringLiteral("0x20000000")));
    const int hardware = m_settings->intValue(QStringLiteral("debug/breakpointHardware"), 1);
    m_breakpointTypeCombo->setCurrentIndex(hardware != 0 ? 1 : 0);
    m_monitorCommandEdit->setText(m_settings->stringValue(
        QStringLiteral("debug/monitorCommand"), QStringLiteral("reset halt")));
    m_elfPathEdit->setText(m_settings->stringValue(QStringLiteral("debug/elfPath")));
    const QString tool = m_settings->stringValue(QStringLiteral("debug/addr2linePath"),
                                                 QStringLiteral("addr2line"))
                             .trimmed();
    m_addr2linePathEdit->setText(tool.isEmpty() ? QStringLiteral("addr2line") : tool);
}

void DebugPane::persistConnection()
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("debug/host"), m_hostEdit->text().trimmed());
    m_settings->setValue(QStringLiteral("debug/port"), m_portSpin->value());
}

void DebugPane::persistMemory()
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("debug/memoryAddress"), m_memoryAddressEdit->text());
    m_settings->setValue(QStringLiteral("debug/memoryLength"), m_memoryLengthSpin->value());
}

void DebugPane::persistBreakpoint()
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("debug/breakpointAddress"), m_breakpointAddressEdit->text());
    m_settings->setValue(QStringLiteral("debug/breakpointHardware"),
                         m_breakpointTypeCombo->currentData().toBool() ? 1 : 0);
}

void DebugPane::persistMonitor()
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("debug/monitorCommand"), m_monitorCommandEdit->text());
}

void DebugPane::persistElf()
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("debug/elfPath"), m_elfPathEdit->text().trimmed());
    const QString tool = m_addr2linePathEdit->text().trimmed();
    m_settings->setValue(QStringLiteral("debug/addr2linePath"),
                         tool.isEmpty() ? QStringLiteral("addr2line") : tool);
}

DebugSnapshot DebugPane::snapshot() const
{
    return m_snapshot;
}

void DebugPane::detachApi()
{
    m_api = nullptr;
    refreshControls();
}

void DebugPane::detachSettings()
{
    m_settings = nullptr;
}

void DebugPane::applySnapshot(const DebugSnapshot &snapshot)
{
    const quint64 previousSymbolRevision = m_symbolRevision;
    m_snapshot = snapshot;
    m_symbolRevision = snapshot.symbols.revision;
    if (m_symbolRevision != previousSymbolRevision) {
        refreshSymbols();
    }
    showStatus();
    refreshControls();
    fillRegisters();
    fillBreakpoints();
    updateSymbolStatus();
    updatePcLabel();

    if (m_snapshot.memory.valid) {
        m_memoryDisplay->setPlainText(
            formatHexDump(m_snapshot.memory.address, m_snapshot.memory.data));
    } else if (!m_snapshot.memory.error.isEmpty()) {
        m_memoryDisplay->setPlainText(
            QStringLiteral("读取失败：%1").arg(m_snapshot.memory.error));
    } else if (m_snapshot.connected) {
        m_memoryDisplay->setPlainText(QStringLiteral("（还没有读取内存）"));
    } else {
        m_memoryDisplay->setPlainText(QStringLiteral("（未连接 GDB Server）"));
    }

    if (m_snapshot.hasError && !m_snapshot.error.isEmpty()) {
        setError(m_snapshot.error);
    } else {
        clearError();
    }
}

void DebugPane::applyLog(const DebugLogEvent &event)
{
    QStringList lines = event.message.split(QLatin1Char('\n'));
    if (lines.size() > 200) {
        lines = lines.mid(0, 200);
        lines.append(QStringLiteral("…（本次日志过长，已截断）"));
    }
    const QString prefix = QStringLiteral("[%1] %2 ")
                               .arg(timestampText(event.timestampNs), levelText(event.level));
    for (const QString &line : lines) {
        m_log->appendPlainText(prefix + line.left(4000));
    }
}

void DebugPane::showOverflow(int dropped)
{
    showNotice(QStringLiteral("显示队列溢出：丢弃了 %1 条事件（状态快照优先保留）").arg(dropped));
}

void DebugPane::showStatus()
{
    QString text = stateLabel(m_snapshot.state);
    if (m_snapshot.connected) {
        if (m_snapshot.running) {
            text += QStringLiteral(" · 目标运行中");
        } else if (m_snapshot.hasStop) {
            const StopReply &stop = m_snapshot.stop;
            switch (stop.kind) {
            case StopKind::Stopped:
                text += QStringLiteral(" · %1（信号 %2）")
                            .arg(signalName(stop.signal),
                                 QStringLiteral("%1").arg(stop.signal, 2, 16, QLatin1Char('0')));
                break;
            case StopKind::Exited:
                text += QStringLiteral(" · 目标已退出（退出码 %1）").arg(stop.signal);
                break;
            case StopKind::Terminated:
                text += QStringLiteral(" · 目标已终止（信号 %1）").arg(stop.signal);
                break;
            }
        }
    }
    m_statusLabel->setText(text);
    m_statusLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-weight: 600; }")
            .arg(stateColor(m_snapshot.state)));
}

void DebugPane::refreshControls()
{
    const bool hasApi = m_api != nullptr;
    const bool connected = m_snapshot.connected;
    const bool connecting = m_snapshot.state == DebugState::Connecting;
    const bool halted = connected && !m_snapshot.running;

    m_connectButton->setEnabled(hasApi && !connected && !connecting);
    m_disconnectButton->setEnabled(hasApi && (connected || connecting));
    m_haltButton->setEnabled(hasApi && connected && m_snapshot.running);
    m_resumeButton->setEnabled(hasApi && halted);
    m_stepButton->setEnabled(hasApi && halted);
    m_resetButton->setEnabled(hasApi && connected);
    m_refreshRegistersButton->setEnabled(hasApi && halted);
    m_readMemoryButton->setEnabled(hasApi && halted);
    m_writeMemoryButton->setEnabled(hasApi && halted);
    m_addBreakpointButton->setEnabled(hasApi && halted);
    m_removeBreakpointButton->setEnabled(hasApi && halted);
    m_monitorSendButton->setEnabled(hasApi && halted);

    m_loadElfButton->setEnabled(hasApi);
    m_clearElfButton->setEnabled(hasApi && m_snapshot.symbols.loaded);
    m_symbolSearchButton->setEnabled(hasApi);
    m_symbolSearchEdit->setEnabled(hasApi);
    m_symbolTable->setEnabled(hasApi);
    m_symbolBreakpointButton->setEnabled(hasApi && halted && m_snapshot.symbols.loaded
                                         && m_symbolTable->currentRow() >= 0);
}

void DebugPane::fillRegisters()
{
    for (int index = 0; index < CortexMRegisterCount; ++index) {
        const QString name = cortexMRegisterName(index);
        std::optional<quint32> value;
        for (const RegisterValue &entry : m_snapshot.registers) {
            if (entry.name == name) {
                value = entry.value;
                break;
            }
        }
        auto *nameItem = m_registerTable->item(index, 0);
        if (nameItem == nullptr) {
            nameItem = new QTableWidgetItem();
            m_registerTable->setItem(index, 0, nameItem);
        }
        nameItem->setText(name);
        auto *valueItem = m_registerTable->item(index, 1);
        if (valueItem == nullptr) {
            valueItem = new QTableWidgetItem();
            m_registerTable->setItem(index, 1, valueItem);
        }
        valueItem->setText(registerValueText(value));
    }
}

void DebugPane::fillBreakpoints()
{
    // Rebuilding the table must not look like a user selection.
    const QSignalBlocker blocker(m_breakpointTable);
    m_breakpointTable->setRowCount(0);
    for (const DebugBreakpoint &breakpoint : m_snapshot.breakpoints) {
        const int row = m_breakpointTable->rowCount();
        m_breakpointTable->insertRow(row);
        auto *addressItem = new QTableWidgetItem(
            QStringLiteral("0x%1").arg(QString::number(breakpoint.address, 16)));
        addressItem->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(breakpoint.address));
        auto *typeItem = new QTableWidgetItem(
            breakpoint.hardware ? QStringLiteral("硬件") : QStringLiteral("软件"));
        typeItem->setData(Qt::UserRole, breakpoint.hardware);
        m_breakpointTable->setItem(row, 0, addressItem);
        m_breakpointTable->setItem(row, 1, typeItem);
    }
}

void DebugPane::refreshSymbols()
{
    if (m_api == nullptr) {
        return;
    }
    QVector<ElfSymbol> symbols;
    try {
        symbols = m_api->symbols(m_symbolSearchEdit->text(), MaxSymbolRows);
    } catch (const std::exception &error) {
        setError(QStringLiteral("读取符号表失败：%1").arg(QString::fromUtf8(error.what())));
        return;
    } catch (...) {
        setError(QStringLiteral("读取符号表失败：未知错误"));
        return;
    }

    const QSignalBlocker blocker(m_symbolTable);
    m_symbolTable->setRowCount(0);
    const int count =
        static_cast<int>(std::min<qsizetype>(symbols.size(), MaxSymbolRows));
    for (int row = 0; row < count; ++row) {
        const ElfSymbol &symbol = symbols.at(row);
        m_symbolTable->insertRow(row);

        auto *nameItem = new QTableWidgetItem(
            symbol.name.isEmpty() ? QStringLiteral("（无名）") : symbol.name);
        if (symbol.thumbBit()) {
            nameItem->setToolTip(QStringLiteral("ELF 符号值 %1（Thumb 位已清除后显示地址）")
                                     .arg(formatCodeAddress(symbol.value)));
        }
        auto *addressItem = new QTableWidgetItem(formatCodeAddress(symbol.address()));
        addressItem->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(symbol.address()));
        auto *sizeItem = new QTableWidgetItem(QString::number(symbol.size));
        auto *typeItem = new QTableWidgetItem(elfSymbolTypeName(symbol.type));
        auto *bindItem = new QTableWidgetItem(elfSymbolBindName(symbol.bind));
        auto *sectionItem = new QTableWidgetItem(QString::number(symbol.sectionIndex));

        m_symbolTable->setItem(row, 0, nameItem);
        m_symbolTable->setItem(row, 1, addressItem);
        m_symbolTable->setItem(row, 2, sizeItem);
        m_symbolTable->setItem(row, 3, typeItem);
        m_symbolTable->setItem(row, 4, bindItem);
        m_symbolTable->setItem(row, 5, sectionItem);
    }
    refreshControls();
}

void DebugPane::updateSymbolStatus()
{
    const DebugSymbolInfo &info = m_snapshot.symbols;
    QString text;
    QString color = QStringLiteral("#6e7781");
    if (info.loaded) {
        text = QStringLiteral("%1 · %2 个符号 · %3 · %4")
                   .arg(info.path,
                        QString::number(info.count),
                        info.tableName,
                        info.is64Bit ? QStringLiteral("ELF64") : QStringLiteral("ELF32"));
        color = QStringLiteral("#1a7f37");
        if (info.truncated) {
            text += QStringLiteral(" · 已截断");
            color = QStringLiteral("#9a6700");
        }
    } else {
        text = QStringLiteral("未加载 ELF：加载后可搜索符号、按符号设断点、显示 PC 源码位置");
    }
    if (!info.error.isEmpty()) {
        text += QStringLiteral(" · %1").arg(info.error);
        color = QStringLiteral("#9a6700");
    }
    m_symbolStatusLabel->setText(text.left(1200));
    m_symbolStatusLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
}

void DebugPane::updatePcLabel()
{
    const DebugPcInfo &pc = m_snapshot.pc;
    QString text;
    if (!pc.valid) {
        text = QStringLiteral("PC：（连接并暂停后显示符号与源码位置）");
    } else {
        text = QStringLiteral("PC %1").arg(formatCodeAddress(pc.address));
        if (!pc.symbol.isEmpty()) {
            text += QStringLiteral(" · %1").arg(pc.symbol);
            if (pc.offset > 0) {
                text += QStringLiteral("+0x%1").arg(QString::number(pc.offset, 16));
            }
        } else if (m_snapshot.symbols.loaded) {
            text += QStringLiteral(" · 没有覆盖该地址的函数符号");
        }
        if (pc.hasSource) {
            text += QStringLiteral(" · %1:%2").arg(pc.file).arg(pc.line);
        } else if (!pc.function.isEmpty()) {
            text += QStringLiteral(" · %1（无行号）").arg(pc.function);
        } else if (!pc.error.isEmpty()) {
            text += QStringLiteral(" · 源码位置不可用：%1").arg(pc.error);
        } else if (m_snapshot.symbols.loaded) {
            text += QStringLiteral(" · 源码位置不可用");
        }
    }
    m_pcLabel->setText(text.left(1500));
}

void DebugPane::setError(const QString &message)
{
    m_errorLabel->setText(message);
    m_errorLabel->show();
}

void DebugPane::clearError()
{
    m_errorLabel->clear();
    m_errorLabel->hide();
}

void DebugPane::showNotice(const QString &message)
{
    m_noticeLabel->setText(message);
    m_noticeLabel->show();
    m_noticeTimer->start();
}

bool DebugPane::addressFromEdit(QLineEdit *edit, quint64 *value)
{
    const std::optional<quint64> parsed = parseAddressText(edit->text());
    if (!parsed.has_value()) {
        setError(QStringLiteral("地址必须是十进制或 0x 开头的十六进制整数：%1")
                     .arg(edit->text().trimmed()));
        return false;
    }
    *value = *parsed;
    return true;
}

bool DebugPane::selectedBreakpoint(quint64 *address, bool *hardware) const
{
    const int row = m_breakpointTable->currentRow();
    if (row < 0) {
        return false;
    }
    const QTableWidgetItem *addressItem = m_breakpointTable->item(row, 0);
    const QTableWidgetItem *typeItem = m_breakpointTable->item(row, 1);
    if (addressItem == nullptr || typeItem == nullptr) {
        return false;
    }
    *address = addressItem->data(Qt::UserRole).toULongLong();
    *hardware = typeItem->data(Qt::UserRole).toBool();
    return true;
}

// ---- actions --------------------------------------------------------------------

void DebugPane::onConnectClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const QString host = m_hostEdit->text().trimmed();
    const DebugRequestResult result = m_api->connect(host, m_portSpin->value());
    if (!result) {
        setError(QStringLiteral("连接失败：%1").arg(result.message));
        return;
    }
    clearError();
    persistConnection();
}

void DebugPane::onDisconnectClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const DebugRequestResult result = m_api->disconnect();
    if (!result) {
        setError(QStringLiteral("断开失败：%1").arg(result.message));
        return;
    }
    clearError();
}

void DebugPane::onHaltClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const DebugRequestResult result = m_api->halt();
    if (!result) {
        setError(QStringLiteral("暂停失败：%1").arg(result.message));
        return;
    }
    clearError();
}

void DebugPane::onResumeClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const DebugRequestResult result = m_api->resume();
    if (!result) {
        setError(QStringLiteral("继续失败：%1").arg(result.message));
        return;
    }
    clearError();
}

void DebugPane::onStepClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const DebugRequestResult result = m_api->step();
    if (!result) {
        setError(QStringLiteral("单步失败：%1").arg(result.message));
        return;
    }
    clearError();
}

void DebugPane::onResetClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const DebugRequestResult result = m_api->reset();
    if (!result) {
        setError(QStringLiteral("复位失败：%1").arg(result.message));
        return;
    }
    clearError();
}

void DebugPane::onRefreshRegistersClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const DebugRequestResult result = m_api->readRegisters();
    if (!result) {
        setError(QStringLiteral("读取寄存器失败：%1").arg(result.message));
        return;
    }
    clearError();
}

void DebugPane::onReadMemoryClicked()
{
    if (m_api == nullptr) {
        return;
    }
    quint64 address = 0;
    if (!addressFromEdit(m_memoryAddressEdit, &address)) {
        return;
    }
    const DebugRequestResult result = m_api->readMemory(address, m_memoryLengthSpin->value());
    if (!result) {
        setError(QStringLiteral("读取内存失败：%1").arg(result.message));
        return;
    }
    clearError();
    persistMemory();
}

void DebugPane::onWriteMemoryClicked()
{
    if (m_api == nullptr) {
        return;
    }
    quint64 address = 0;
    if (!addressFromEdit(m_memoryAddressEdit, &address)) {
        return;
    }
    QString error;
    const std::optional<QByteArray> data = parseHexBytes(m_memoryWriteEdit->text(), &error);
    if (!data.has_value()) {
        setError(QStringLiteral("写入数据无效：%1").arg(error));
        return;
    }
    if (data->isEmpty()) {
        setError(QStringLiteral("写入数据不能为空"));
        return;
    }
    const DebugRequestResult result = m_api->writeMemory(address, *data);
    if (!result) {
        setError(QStringLiteral("写内存失败：%1").arg(result.message));
        return;
    }
    clearError();
    persistMemory();
}

void DebugPane::onAddBreakpointClicked()
{
    if (m_api == nullptr) {
        return;
    }
    quint64 address = 0;
    if (!addressFromEdit(m_breakpointAddressEdit, &address)) {
        return;
    }
    const bool hardware = m_breakpointTypeCombo->currentData().toBool();
    const DebugRequestResult result =
        m_api->setBreakpoint(address, hardware, DefaultBreakpointSize);
    if (!result) {
        setError(QStringLiteral("设置断点失败：%1").arg(result.message));
        return;
    }
    clearError();
    persistBreakpoint();
}

void DebugPane::onRemoveBreakpointClicked()
{
    if (m_api == nullptr) {
        return;
    }
    quint64 address = 0;
    bool hardware = m_breakpointTypeCombo->currentData().toBool();
    if (!selectedBreakpoint(&address, &hardware)) {
        if (!addressFromEdit(m_breakpointAddressEdit, &address)) {
            return;
        }
    }
    const DebugRequestResult result =
        m_api->clearBreakpoint(address, hardware, DefaultBreakpointSize);
    if (!result) {
        setError(QStringLiteral("清除断点失败：%1").arg(result.message));
        return;
    }
    clearError();
    persistBreakpoint();
}

void DebugPane::onBreakpointSelectionChanged()
{
    quint64 address = 0;
    bool hardware = false;
    if (!selectedBreakpoint(&address, &hardware)) {
        return;
    }
    const QSignalBlocker addressBlocker(m_breakpointAddressEdit);
    const QSignalBlocker typeBlocker(m_breakpointTypeCombo);
    m_breakpointAddressEdit->setText(QStringLiteral("0x%1").arg(QString::number(address, 16)));
    m_breakpointTypeCombo->setCurrentIndex(hardware ? 1 : 0);
}

void DebugPane::onMonitorSendClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const QString command = m_monitorCommandEdit->text().trimmed();
    if (command.isEmpty()) {
        setError(QStringLiteral("monitor 命令不能为空"));
        return;
    }
    const DebugRequestResult result = m_api->monitor(command);
    if (!result) {
        setError(QStringLiteral("monitor 失败：%1").arg(result.message));
        return;
    }
    clearError();
    persistMonitor();
}

void DebugPane::onLoadElfClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const QString path = m_elfPathEdit->text().trimmed();
    if (path.isEmpty()) {
        setError(QStringLiteral("ELF 文件路径不能为空"));
        return;
    }
    const DebugRequestResult result =
        m_api->loadElf(path, m_addr2linePathEdit->text().trimmed());
    if (!result) {
        setError(QStringLiteral("加载 ELF 失败：%1").arg(result.message));
        return;
    }
    clearError();
    persistElf();
    // A fake facade answers synchronously; the real service publishes a
    // snapshot, whose symbol revision also refreshes the table.
    refreshSymbols();
}

void DebugPane::onClearElfClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const DebugRequestResult result = m_api->clearElf();
    if (!result) {
        setError(QStringLiteral("清除符号表失败：%1").arg(result.message));
        return;
    }
    clearError();
    refreshSymbols();
}

void DebugPane::onSymbolSearchClicked()
{
    if (m_api == nullptr) {
        return;
    }
    refreshSymbols();
}

void DebugPane::onSymbolSelectionChanged()
{
    refreshControls();
}

void DebugPane::onSymbolBreakpointClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const int row = m_symbolTable->currentRow();
    if (row < 0) {
        setError(QStringLiteral("先在符号表里选择一个符号"));
        return;
    }
    const QTableWidgetItem *nameItem = m_symbolTable->item(row, 0);
    const QTableWidgetItem *addressItem = m_symbolTable->item(row, 1);
    if (addressItem == nullptr) {
        setError(QStringLiteral("选中的符号没有地址"));
        return;
    }
    const quint64 address = normalizeCodeAddress(
        addressItem->data(Qt::UserRole).toULongLong());
    const bool hardware = m_breakpointTypeCombo->currentData().toBool();
    const DebugRequestResult result =
        m_api->setBreakpoint(address, hardware, DefaultBreakpointSize);
    if (!result) {
        setError(QStringLiteral("按符号设置断点失败：%1").arg(result.message));
        return;
    }
    clearError();
    {
        const QSignalBlocker blocker(m_breakpointAddressEdit);
        m_breakpointAddressEdit->setText(formatCodeAddress(address));
    }
    persistBreakpoint();
    const QString symbolName = nameItem != nullptr ? nameItem->text() : QString();
    showNotice(QStringLiteral("已在 %1（%2）设置%3")
                   .arg(symbolName.isEmpty() ? QStringLiteral("符号") : symbolName,
                        formatCodeAddress(address),
                        hardware ? QStringLiteral("硬件断点") : QStringLiteral("软件断点")));
}

} // namespace egt::debug
