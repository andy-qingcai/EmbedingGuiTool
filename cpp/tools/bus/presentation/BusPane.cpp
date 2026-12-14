#include "tools/bus/presentation/BusPane.h"

#include "core/Settings.h"
#include "tools/bus/application/Api.h"
#include "tools/bus/application/Messages.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace egt::bus {
namespace {

const QString kErrorColor = QStringLiteral("#cf222e");
const QString kNoticeColor = QStringLiteral("#9a6700");
const QString kWarningColor = QStringLiteral("#bc4c00");

QString csvEscape(const QString &value)
{
    if (!value.contains(QLatin1Char(',')) && !value.contains(QLatin1Char('"'))
        && !value.contains(QLatin1Char('\n')) && !value.contains(QLatin1Char('\r'))) {
        return value;
    }
    QString escaped = value;
    escaped.replace(QStringLiteral("\""), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QTableWidgetItem *makeItem(const QString &text, Qt::Alignment alignment = Qt::AlignLeft)
{
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(alignment);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

QComboBox *makeChannelCombo(QWidget *parent, bool optional)
{
    auto *combo = new QComboBox(parent);
    combo->setMinimumContentsLength(8);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    combo->addItem(optional ? QStringLiteral("(无)") : QStringLiteral("(选择通道)"), QString());
    return combo;
}

bool containsName(const QStringList &names, const QString &name)
{
    return !name.isEmpty() && names.contains(name);
}

void fillRequiredCombo(QComboBox *combo, const QStringList &names, const QString &preferred,
                       const QString &saved, int fallbackIndex)
{
    QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(QStringLiteral("(选择通道)"), QString());
    for (const QString &name : names) {
        combo->addItem(name, name);
    }
    QString chosen;
    if (containsName(names, preferred)) {
        chosen = preferred;
    } else if (containsName(names, saved)) {
        chosen = saved;
    } else if (!names.isEmpty()) {
        const int index = std::clamp(fallbackIndex, 0, int(names.size()) - 1);
        chosen = names.at(index);
    }
    const int index = combo->findData(chosen);
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

void fillOptionalCombo(QComboBox *combo, const QStringList &names, const QString &preferred,
                       const QString &saved, int fallbackIndex)
{
    QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(QStringLiteral("(无)"), QString());
    for (const QString &name : names) {
        combo->addItem(name, name);
    }
    QString chosen;
    if (containsName(names, preferred)) {
        chosen = preferred;
    } else if (containsName(names, saved)) {
        chosen = saved;
    } else if (fallbackIndex >= 0 && fallbackIndex < int(names.size())) {
        chosen = names.at(fallbackIndex);
    }
    const int index = combo->findData(chosen);
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

QString protocolStatsText(const BusSnapshot &snapshot)
{
    if (snapshot.totalEvents <= 0) {
        return QStringLiteral("尚未解码");
    }
    QStringList parts;
    parts.append(QStringLiteral("事件 %1").arg(formatCount(snapshot.totalEvents)));
    parts.append(QStringLiteral("错误 %1").arg(formatCount(snapshot.stats.errors)));
    switch (snapshot.protocol) {
    case BusProtocol::Uart:
        parts.append(QStringLiteral("字节 %1").arg(formatCount(snapshot.stats.uartBytes)));
        parts.append(QStringLiteral("校验错 %1").arg(formatCount(snapshot.stats.uartParityErrors)));
        parts.append(QStringLiteral("停止位错 %1")
                         .arg(formatCount(snapshot.stats.uartFramingErrors)));
        break;
    case BusProtocol::I2c:
        parts.append(QStringLiteral("事务 %1").arg(formatCount(snapshot.stats.i2cTransactions)));
        parts.append(QStringLiteral("数据字节 %1")
                         .arg(formatCount(snapshot.stats.i2cDataBytes)));
        parts.append(QStringLiteral("NACK %1").arg(formatCount(snapshot.stats.i2cNacks)));
        parts.append(QStringLiteral("重复 START %1")
                         .arg(formatCount(snapshot.stats.i2cRepeatedStarts)));
        break;
    case BusProtocol::Spi:
        parts.append(QStringLiteral("传输 %1").arg(formatCount(snapshot.stats.spiTransfers)));
        parts.append(QStringLiteral("词 %1").arg(formatCount(snapshot.stats.spiWords)));
        parts.append(QStringLiteral("错误 %1").arg(formatCount(snapshot.stats.spiErrors)));
        break;
    }
    return parts.join(QStringLiteral(" · "));
}

QString kindTitle(const QString &kind)
{
    if (kind == QLatin1String(kinds::kUartByte)) {
        return QStringLiteral("UART 字节");
    }
    if (kind == QLatin1String(kinds::kUartError)) {
        return QStringLiteral("UART 错误");
    }
    if (kind == QLatin1String(kinds::kI2cStart)) {
        return QStringLiteral("START");
    }
    if (kind == QLatin1String(kinds::kI2cRepeatStart)) {
        return QStringLiteral("重复 START");
    }
    if (kind == QLatin1String(kinds::kI2cStop)) {
        return QStringLiteral("STOP");
    }
    if (kind == QLatin1String(kinds::kI2cAddress)) {
        return QStringLiteral("地址");
    }
    if (kind == QLatin1String(kinds::kI2cData)) {
        return QStringLiteral("数据");
    }
    if (kind == QLatin1String(kinds::kI2cTransfer)) {
        return QStringLiteral("事务");
    }
    if (kind == QLatin1String(kinds::kI2cError)) {
        return QStringLiteral("I2C 错误");
    }
    if (kind == QLatin1String(kinds::kSpiWord)) {
        return QStringLiteral("SPI 字");
    }
    if (kind == QLatin1String(kinds::kSpiTransfer)) {
        return QStringLiteral("SPI 传输");
    }
    if (kind == QLatin1String(kinds::kSpiError)) {
        return QStringLiteral("SPI 错误");
    }
    return kind;
}

} // namespace

QString formatCaptureTime(double seconds)
{
    if (!std::isfinite(seconds)) {
        return QStringLiteral("—");
    }
    if (seconds == 0.0) {
        return QStringLiteral("0");
    }
    if (seconds >= 1.0) {
        return QString::number(seconds, 'f', 6) + QStringLiteral(" s");
    }
    if (seconds >= 1e-3) {
        return QString::number(seconds * 1e3, 'f', 3) + QStringLiteral(" ms");
    }
    if (seconds >= 1e-6) {
        return QString::number(seconds * 1e6, 'f', 3) + QStringLiteral(" µs");
    }
    return QString::number(seconds * 1e9, 'f', 3) + QStringLiteral(" ns");
}

QString formatCount(qint64 value)
{
    QString digits = QString::number(value);
    for (qsizetype index = digits.size() - 3; index > 0; index -= 3) {
        digits.insert(index, QLatin1Char(','));
    }
    return digits;
}

BusPane::BusPane(IBusApi &api, Settings *settings, QWidget *parent)
    : BusPane(api, settings, FilePicker{}, ExportPicker{}, parent)
{
}

BusPane::BusPane(IBusApi &api, Settings *settings, FilePicker filePicker,
                 ExportPicker exportPicker, QWidget *parent)
    : QWidget(parent), m_api(api), m_settings(settings), m_filePicker(std::move(filePicker)),
      m_exportPicker(std::move(exportPicker))
{
    buildUi();
    if (!m_filePicker) {
        m_filePicker = [this](QWidget *dialogParent) {
            QString start = m_lastPath;
            if (!start.isEmpty()) {
                start = QFileInfo(start).absolutePath();
            }
            return QFileDialog::getOpenFileName(
                dialogParent, QStringLiteral("打开逻辑分析数据"), start,
                QStringLiteral("逻辑分析文件 (*.csv *.vcd *.txt);;CSV 文件 (*.csv *.txt);;"
                               "VCD 文件 (*.vcd);;所有文件 (*)"));
        };
    }
    if (!m_exportPicker) {
        m_exportPicker = [this](QWidget *dialogParent, const QString &suggested) {
            QString start = m_lastExportDir;
            if (start.isEmpty() && m_snapshot && !m_snapshot->path.isEmpty()) {
                start = QFileInfo(m_snapshot->path).absolutePath();
            }
            return QFileDialog::getSaveFileName(
                dialogParent, QStringLiteral("导出解码事件 CSV"),
                QDir(start).filePath(suggested),
                QStringLiteral("CSV 文件 (*.csv);;所有文件 (*)"));
        };
    }
    applySettings();
    // Connect after applySettings(): the constructor must not write settings,
    // and a programmatic index change while reading them must not either.
    connect(m_formatCombo, &QComboBox::currentIndexChanged, this,
            [this]() { persistFormat(formatFromUi()); });
    onProtocolChanged();
    syncStatus();
}

BusPane::~BusPane() = default;

void BusPane::buildUi()
{
    m_openButton = new QPushButton(QStringLiteral("打开文件…"), this);
    m_openButton->setToolTip(
        QStringLiteral("读取逻辑分析仪导出的 CSV 或 VCD 数字波形（只读）"));
    m_exportButton = new QPushButton(QStringLiteral("导出事件 CSV…"), this);
    m_exportButton->setToolTip(
        QStringLiteral("把当前解码事件（表格展示的前 %1 条）写成 CSV").arg(kMaxShownEvents));
    m_formatCombo = new QComboBox(this);
    m_formatCombo->addItem(captureFormatTitle(CaptureFormat::Auto), int(CaptureFormat::Auto));
    m_formatCombo->addItem(captureFormatTitle(CaptureFormat::Csv), int(CaptureFormat::Csv));
    m_formatCombo->addItem(captureFormatTitle(CaptureFormat::Vcd), int(CaptureFormat::Vcd));
    m_formatCombo->setToolTip(
        QStringLiteral("自动识别：首个非空行以 $ 开头或含 $timescale 按 VCD，否则按 CSV"));
    m_sourceLabel = new QLabel(QStringLiteral("未加载数据"), this);
    m_sourceLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_sourceLabel->setMinimumWidth(120);

    auto *fileRow = new QHBoxLayout();
    fileRow->addWidget(new QLabel(QStringLiteral("格式"), this));
    fileRow->addWidget(m_formatCombo);
    fileRow->addWidget(m_openButton);
    fileRow->addWidget(m_exportButton);
    fileRow->addSpacing(8);
    fileRow->addWidget(new QLabel(QStringLiteral("来源"), this));
    fileRow->addWidget(m_sourceLabel, 1);

    m_protocolCombo = new QComboBox(this);
    m_protocolCombo->addItem(QStringLiteral("UART"), int(BusProtocol::Uart));
    m_protocolCombo->addItem(QStringLiteral("I2C"), int(BusProtocol::I2c));
    m_protocolCombo->addItem(QStringLiteral("SPI"), int(BusProtocol::Spi));
    auto *protocolRow = new QHBoxLayout();
    protocolRow->addWidget(new QLabel(QStringLiteral("协议"), this));
    protocolRow->addWidget(m_protocolCombo);
    protocolRow->addStretch(1);

    // ---- UART ---------------------------------------------------------------
    m_uartRow = new QWidget(this);
    m_uartChannelCombo = makeChannelCombo(m_uartRow, false);
    m_baudSpin = new QSpinBox(m_uartRow);
    m_baudSpin->setRange(1, 100000000);
    m_baudSpin->setValue(115200);
    m_baudSpin->setGroupSeparatorShown(true);
    m_baudSpin->setToolTip(QStringLiteral("波特率（1..100,000,000）"));
    m_dataBitsCombo = new QComboBox(m_uartRow);
    for (int bits = 5; bits <= 9; ++bits) {
        m_dataBitsCombo->addItem(QString::number(bits), bits);
    }
    m_dataBitsCombo->setCurrentIndex(m_dataBitsCombo->findData(8));
    m_parityCombo = new QComboBox(m_uartRow);
    m_parityCombo->addItem(QStringLiteral("无校验"), int(UartParity::None));
    m_parityCombo->addItem(QStringLiteral("偶校验"), int(UartParity::Even));
    m_parityCombo->addItem(QStringLiteral("奇校验"), int(UartParity::Odd));
    m_stopBitsCombo = new QComboBox(m_uartRow);
    m_stopBitsCombo->addItem(QStringLiteral("1 停止位"), 1);
    m_stopBitsCombo->addItem(QStringLiteral("2 停止位"), 2);
    auto *uartLayout = new QHBoxLayout(m_uartRow);
    uartLayout->setContentsMargins(0, 0, 0, 0);
    uartLayout->addWidget(new QLabel(QStringLiteral("RX"), m_uartRow));
    uartLayout->addWidget(m_uartChannelCombo);
    uartLayout->addWidget(new QLabel(QStringLiteral("波特率"), m_uartRow));
    uartLayout->addWidget(m_baudSpin);
    uartLayout->addWidget(new QLabel(QStringLiteral("数据位"), m_uartRow));
    uartLayout->addWidget(m_dataBitsCombo);
    uartLayout->addWidget(new QLabel(QStringLiteral("校验"), m_uartRow));
    uartLayout->addWidget(m_parityCombo);
    uartLayout->addWidget(new QLabel(QStringLiteral("停止位"), m_uartRow));
    uartLayout->addWidget(m_stopBitsCombo);
    uartLayout->addStretch(1);

    // ---- I2C ----------------------------------------------------------------
    m_i2cRow = new QWidget(this);
    m_i2cSclCombo = makeChannelCombo(m_i2cRow, false);
    m_i2cSdaCombo = makeChannelCombo(m_i2cRow, false);
    auto *i2cLayout = new QHBoxLayout(m_i2cRow);
    i2cLayout->setContentsMargins(0, 0, 0, 0);
    i2cLayout->addWidget(new QLabel(QStringLiteral("SCL"), m_i2cRow));
    i2cLayout->addWidget(m_i2cSclCombo);
    i2cLayout->addWidget(new QLabel(QStringLiteral("SDA"), m_i2cRow));
    i2cLayout->addWidget(m_i2cSdaCombo);
    i2cLayout->addStretch(1);

    // ---- SPI ----------------------------------------------------------------
    m_spiRow = new QWidget(this);
    m_spiSclkCombo = makeChannelCombo(m_spiRow, false);
    m_spiMosiCombo = makeChannelCombo(m_spiRow, true);
    m_spiMisoCombo = makeChannelCombo(m_spiRow, true);
    m_spiCsCombo = makeChannelCombo(m_spiRow, true);
    m_spiModeCombo = new QComboBox(m_spiRow);
    m_spiModeCombo->addItem(QStringLiteral("Mode 0 (CPOL=0, CPHA=0)"), 0);
    m_spiModeCombo->addItem(QStringLiteral("Mode 1 (CPOL=0, CPHA=1)"), 1);
    m_spiModeCombo->addItem(QStringLiteral("Mode 2 (CPOL=1, CPHA=0)"), 2);
    m_spiModeCombo->addItem(QStringLiteral("Mode 3 (CPOL=1, CPHA=1)"), 3);
    m_spiBitsSpin = new QSpinBox(m_spiRow);
    m_spiBitsSpin->setRange(4, 32);
    m_spiBitsSpin->setValue(8);
    m_spiBitsSpin->setToolTip(QStringLiteral("每个词的位数（4..32）"));
    m_spiOrderCombo = new QComboBox(m_spiRow);
    m_spiOrderCombo->addItem(QStringLiteral("MSB 优先"), int(SpiBitOrder::MsbFirst));
    m_spiOrderCombo->addItem(QStringLiteral("LSB 优先"), int(SpiBitOrder::LsbFirst));
    auto *spiLayout = new QHBoxLayout(m_spiRow);
    spiLayout->setContentsMargins(0, 0, 0, 0);
    spiLayout->addWidget(new QLabel(QStringLiteral("SCLK"), m_spiRow));
    spiLayout->addWidget(m_spiSclkCombo);
    spiLayout->addWidget(new QLabel(QStringLiteral("MOSI"), m_spiRow));
    spiLayout->addWidget(m_spiMosiCombo);
    spiLayout->addWidget(new QLabel(QStringLiteral("MISO"), m_spiRow));
    spiLayout->addWidget(m_spiMisoCombo);
    spiLayout->addWidget(new QLabel(QStringLiteral("CS"), m_spiRow));
    spiLayout->addWidget(m_spiCsCombo);
    spiLayout->addWidget(m_spiModeCombo);
    spiLayout->addWidget(new QLabel(QStringLiteral("位宽"), m_spiRow));
    spiLayout->addWidget(m_spiBitsSpin);
    spiLayout->addWidget(m_spiOrderCombo);
    spiLayout->addStretch(1);

    m_decodeButton = new QPushButton(QStringLiteral("解码"), this);
    m_decodeButton->setDefault(true);
    m_summaryLabel = new QLabel(QStringLiteral("尚未加载数据"), this);
    m_summaryLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_statsLabel = new QLabel(QStringLiteral("尚未解码"), this);
    m_statsLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *actionRow = new QHBoxLayout();
    actionRow->addWidget(m_decodeButton);
    actionRow->addSpacing(8);
    actionRow->addWidget(m_summaryLabel, 1);
    actionRow->addWidget(m_statsLabel);

    m_messageLabel = new QLabel(this);
    m_messageLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kWarningColor));
    m_messageLabel->hide();
    m_errorLabel = new QLabel(this);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kErrorColor));
    m_errorLabel->hide();
    m_noticeLabel = new QLabel(this);
    m_noticeLabel->setWordWrap(true);
    m_noticeLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kNoticeColor));
    m_noticeLabel->hide();

    m_eventsTable = new QTableWidget(0, 6, this);
    m_eventsTable->setHorizontalHeaderLabels({QStringLiteral("时间"), QStringLiteral("协议"),
                                              QStringLiteral("类型"), QStringLiteral("摘要"),
                                              QStringLiteral("详情"), QStringLiteral("错误")});
    m_eventsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_eventsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_eventsTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_eventsTable->setAlternatingRowColors(true);
    m_eventsTable->verticalHeader()->setVisible(false);
    m_eventsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_eventsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_eventsTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_eventsTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_eventsTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    m_eventsTable->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(fileRow);
    layout->addLayout(protocolRow);
    layout->addWidget(m_uartRow);
    layout->addWidget(m_i2cRow);
    layout->addWidget(m_spiRow);
    layout->addLayout(actionRow);
    layout->addWidget(m_messageLabel);
    layout->addWidget(m_errorLabel);
    layout->addWidget(m_noticeLabel);
    layout->addWidget(m_eventsTable, 1);

    connect(m_openButton, &QPushButton::clicked, this, &BusPane::onOpen);
    connect(m_decodeButton, &QPushButton::clicked, this, &BusPane::onDecode);
    connect(m_exportButton, &QPushButton::clicked, this, &BusPane::onExport);
    connect(m_protocolCombo, &QComboBox::currentIndexChanged, this,
            &BusPane::onProtocolChanged);
}

void BusPane::applySettings()
{
    if (m_settings == nullptr) {
        return;
    }
    try {
        const int protocol = m_settings->intValue(QStringLiteral("bus/protocol"), 0);
        const int protocolIndex = m_protocolCombo->findData(protocol);
        if (protocolIndex >= 0) {
            m_protocolCombo->setCurrentIndex(protocolIndex);
        }

        int format = m_settings->intValue(QStringLiteral("bus/format"), int(CaptureFormat::Auto));
        if (format != int(CaptureFormat::Auto) && format != int(CaptureFormat::Csv)
            && format != int(CaptureFormat::Vcd)) {
            format = int(CaptureFormat::Auto);
        }
        const int formatIndex = m_formatCombo->findData(format);
        if (formatIndex >= 0) {
            m_formatCombo->setCurrentIndex(formatIndex);
        }

        m_baudSpin->setValue(m_settings->intValue(QStringLiteral("bus/uartBaud"), 115200));
        int dataBits = m_settings->intValue(QStringLiteral("bus/uartDataBits"), 8);
        if (dataBits < 5 || dataBits > 9) {
            dataBits = 8;
        }
        const int dataIndex = m_dataBitsCombo->findData(dataBits);
        if (dataIndex >= 0) {
            m_dataBitsCombo->setCurrentIndex(dataIndex);
        }
        int parity = m_settings->intValue(QStringLiteral("bus/uartParity"), 0);
        if (parity < 0 || parity > 2) {
            parity = 0;
        }
        const int parityIndex = m_parityCombo->findData(parity);
        if (parityIndex >= 0) {
            m_parityCombo->setCurrentIndex(parityIndex);
        }
        int stopBits = m_settings->intValue(QStringLiteral("bus/uartStopBits"), 1);
        if (stopBits != 1 && stopBits != 2) {
            stopBits = 1;
        }
        const int stopIndex = m_stopBitsCombo->findData(stopBits);
        if (stopIndex >= 0) {
            m_stopBitsCombo->setCurrentIndex(stopIndex);
        }

        int mode = m_settings->intValue(QStringLiteral("bus/spiMode"), 0);
        if (mode < 0 || mode > 3) {
            mode = 0;
        }
        const int modeIndex = m_spiModeCombo->findData(mode);
        if (modeIndex >= 0) {
            m_spiModeCombo->setCurrentIndex(modeIndex);
        }
        m_spiBitsSpin->setValue(m_settings->intValue(QStringLiteral("bus/spiBits"), 8));
        int order = m_settings->intValue(QStringLiteral("bus/spiOrder"), int(SpiBitOrder::MsbFirst));
        if (order != int(SpiBitOrder::MsbFirst) && order != int(SpiBitOrder::LsbFirst)) {
            order = int(SpiBitOrder::MsbFirst);
        }
        const int orderIndex = m_spiOrderCombo->findData(order);
        if (orderIndex >= 0) {
            m_spiOrderCombo->setCurrentIndex(orderIndex);
        }

        m_saved.uartChannel = m_settings->stringValue(QStringLiteral("bus/uartChannel"));
        m_saved.i2cScl = m_settings->stringValue(QStringLiteral("bus/i2cScl"));
        m_saved.i2cSda = m_settings->stringValue(QStringLiteral("bus/i2cSda"));
        m_saved.spiSclk = m_settings->stringValue(QStringLiteral("bus/spiSclk"));
        m_saved.spiMosi = m_settings->stringValue(QStringLiteral("bus/spiMosi"));
        m_saved.spiMiso = m_settings->stringValue(QStringLiteral("bus/spiMiso"));
        m_saved.spiCs = m_settings->stringValue(QStringLiteral("bus/spiCs"));
        m_lastPath = m_settings->stringValue(QStringLiteral("bus/lastPath"));
        m_lastExportDir = m_settings->stringValue(QStringLiteral("bus/lastExportDir"));
    } catch (...) {
        // Reading settings is best effort; invalid values fall back to defaults.
    }
}

void BusPane::persistSettings(const BusDecodeConfig &config)
{
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("bus/protocol"), int(config.protocol));
        m_settings->setValue(QStringLiteral("bus/uartChannel"), config.uart.channel);
        m_settings->setValue(QStringLiteral("bus/uartBaud"), config.uart.baud);
        m_settings->setValue(QStringLiteral("bus/uartDataBits"), config.uart.dataBits);
        m_settings->setValue(QStringLiteral("bus/uartParity"), int(config.uart.parity));
        m_settings->setValue(QStringLiteral("bus/uartStopBits"), config.uart.stopBits);
        m_settings->setValue(QStringLiteral("bus/i2cScl"), config.i2c.scl);
        m_settings->setValue(QStringLiteral("bus/i2cSda"), config.i2c.sda);
        m_settings->setValue(QStringLiteral("bus/spiSclk"), config.spi.sclk);
        m_settings->setValue(QStringLiteral("bus/spiMosi"), config.spi.mosi);
        m_settings->setValue(QStringLiteral("bus/spiMiso"), config.spi.miso);
        m_settings->setValue(QStringLiteral("bus/spiCs"), config.spi.cs);
        m_settings->setValue(QStringLiteral("bus/spiMode"), config.spi.cpol * 2 + config.spi.cpha);
        m_settings->setValue(QStringLiteral("bus/spiBits"), config.spi.bits);
        m_settings->setValue(QStringLiteral("bus/spiOrder"), int(config.spi.bitOrder));
        m_settings->sync();
        m_saved.uartChannel = config.uart.channel;
        m_saved.i2cScl = config.i2c.scl;
        m_saved.i2cSda = config.i2c.sda;
        m_saved.spiSclk = config.spi.sclk;
        m_saved.spiMosi = config.spi.mosi;
        m_saved.spiMiso = config.spi.miso;
        m_saved.spiCs = config.spi.cs;
    } catch (...) {
        showNotice(QStringLiteral("无法保存解码配置（设置写入失败）"));
    }
}

void BusPane::persistFormat(CaptureFormat format)
{
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("bus/format"), int(format));
        m_settings->sync();
    } catch (...) {
        showNotice(QStringLiteral("无法保存导入格式（设置写入失败）"));
    }
}

CaptureFormat BusPane::formatFromUi() const
{
    const int format = m_formatCombo->currentData().toInt();
    if (format == int(CaptureFormat::Csv)) {
        return CaptureFormat::Csv;
    }
    if (format == int(CaptureFormat::Vcd)) {
        return CaptureFormat::Vcd;
    }
    return CaptureFormat::Auto;
}

void BusPane::persistLastPath(const QString &path)
{
    m_lastPath = path;
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("bus/lastPath"), path);
        m_settings->sync();
    } catch (...) {
        showNotice(QStringLiteral("无法保存上次打开的路径（设置写入失败）"));
    }
}

void BusPane::persistLastExportDir(const QString &path)
{
    m_lastExportDir = QFileInfo(path).absolutePath();
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("bus/lastExportDir"), m_lastExportDir);
        m_settings->sync();
    } catch (...) {
        // A failed settings write must not hide a successful export.
    }
}

void BusPane::onProtocolChanged()
{
    const int protocol = m_protocolCombo->currentData().toInt();
    m_uartRow->setVisible(protocol == int(BusProtocol::Uart));
    m_i2cRow->setVisible(protocol == int(BusProtocol::I2c));
    m_spiRow->setVisible(protocol == int(BusProtocol::Spi));
}

void BusPane::syncChannels()
{
    const QStringList names = m_snapshot ? m_snapshot->channelNames : QStringList{};
    if (names == m_filledChannels) {
        return;
    }
    m_filledChannels = names;

    fillRequiredCombo(m_uartChannelCombo, names, m_uartChannelCombo->currentData().toString(),
                      m_saved.uartChannel, 0);

    fillRequiredCombo(m_i2cSclCombo, names, m_i2cSclCombo->currentData().toString(),
                      m_saved.i2cScl, 0);
    fillRequiredCombo(m_i2cSdaCombo, names, m_i2cSdaCombo->currentData().toString(),
                      m_saved.i2cSda, 1);

    fillRequiredCombo(m_spiSclkCombo, names, m_spiSclkCombo->currentData().toString(),
                      m_saved.spiSclk, 0);
    fillOptionalCombo(m_spiMosiCombo, names, m_spiMosiCombo->currentData().toString(),
                      m_saved.spiMosi, names.size() >= 2 ? 1 : -1);
    fillOptionalCombo(m_spiMisoCombo, names, m_spiMisoCombo->currentData().toString(),
                      m_saved.spiMiso, names.size() >= 3 ? 2 : -1);
    fillOptionalCombo(m_spiCsCombo, names, m_spiCsCombo->currentData().toString(), m_saved.spiCs,
                      names.size() >= 4 ? 3 : -1);
}

void BusPane::applySnapshot(const BusSnapshotPtr &snapshot)
{
    if (!snapshot) {
        return;
    }
    if (m_snapshot && snapshot->revision < m_snapshot->revision) {
        return; // older state than what is already on screen
    }
    m_snapshot = snapshot;
    syncChannels();
    syncStatus();
    syncTable();
}

void BusPane::onSnapshotsDropped(int count)
{
    m_droppedSnapshots += count;
    syncStatus();
}

void BusPane::syncStatus()
{
    if (!m_snapshot) {
        m_sourceLabel->setText(QStringLiteral("未加载数据"));
        m_summaryLabel->setText(QStringLiteral("尚未加载数据"));
        m_statsLabel->setText(QStringLiteral("尚未解码"));
        m_decodeButton->setEnabled(false);
        m_exportButton->setEnabled(false);
        return;
    }

    const BusSnapshot &snapshot = *m_snapshot;
    if (!snapshot.pendingPath.isEmpty()) {
        m_sourceLabel->setText(QStringLiteral("读取中：%1").arg(snapshot.pendingPath));
    } else if (!snapshot.path.isEmpty()) {
        m_sourceLabel->setText(snapshot.path);
    } else {
        m_sourceLabel->setText(QStringLiteral("未加载数据"));
    }
    m_sourceLabel->setToolTip(m_sourceLabel->text());

    if (snapshot.channelNames.isEmpty()) {
        m_summaryLabel->setText(QStringLiteral("尚未加载数据"));
    } else {
        m_summaryLabel->setText(
            QStringLiteral("%1 · 通道 %2（%3） · 行 %4 · 跳变 %5 · 时长 %6")
                .arg(captureFormatTitle(snapshot.format))
                .arg(snapshot.channelNames.size())
                .arg(snapshot.channelNames.join(QStringLiteral(", ")))
                .arg(formatCount(snapshot.rows))
                .arg(formatCount(snapshot.transitions))
                .arg(formatCaptureTime(snapshot.endTime - snapshot.startTime)));
    }
    m_summaryLabel->setToolTip(m_summaryLabel->text());
    m_statsLabel->setText(protocolStatsText(snapshot));

    if (snapshot.state == BusState::Loading) {
        m_messageLabel->setText(QStringLiteral("正在读取文件…"));
        m_messageLabel->show();
    } else if (snapshot.state == BusState::Decoding) {
        m_messageLabel->setText(QStringLiteral("正在解码…"));
        m_messageLabel->show();
    } else {
        m_messageLabel->clear();
        m_messageLabel->hide();
    }

    if (snapshot.error.isEmpty()) {
        m_errorLabel->clear();
        m_errorLabel->hide();
    } else {
        m_errorLabel->setText(snapshot.error);
        m_errorLabel->show();
    }

    QStringList notices;
    if (!snapshot.notice.isEmpty()) {
        notices.append(snapshot.notice);
    }
    if (snapshot.events.size() > kMaxShownEvents) {
        notices.append(QStringLiteral("表格只显示前 %1 条事件（共 %2 条）")
                           .arg(formatCount(kMaxShownEvents))
                           .arg(formatCount(snapshot.events.size())));
    }
    if (m_droppedSnapshots > 0) {
        notices.append(QStringLiteral("界面处理落后，丢弃了 %1 个中间状态")
                           .arg(m_droppedSnapshots));
    }
    if (notices.isEmpty()) {
        m_noticeLabel->clear();
        m_noticeLabel->hide();
    } else {
        m_noticeLabel->setText(notices.join(QStringLiteral("；")));
        m_noticeLabel->show();
    }

    m_decodeButton->setEnabled(!snapshot.channelNames.isEmpty() && !isBusy(snapshot.state));
    m_exportButton->setEnabled(!snapshot.events.isEmpty());
}

void BusPane::syncTable()
{
    static const QVector<BusEvent> kNoEvents;
    const QVector<BusEvent> &events = m_snapshot ? m_snapshot->events : kNoEvents;
    const int shown = std::min(int(events.size()), kMaxShownEvents);
    m_eventsTable->setUpdatesEnabled(false);
    m_eventsTable->clearContents();
    m_eventsTable->setRowCount(shown);
    const QBrush errorBackground{QColor(QStringLiteral("#fff1f0"))};
    const QBrush errorForeground{QColor(kErrorColor)};
    for (int row = 0; row < shown; ++row) {
        const BusEvent &event = events.at(row);
        QTableWidgetItem *timeItem = makeItem(formatCaptureTime(event.time),
                                              Qt::AlignRight | Qt::AlignVCenter);
        timeItem->setToolTip(QString::number(event.time, 'f', 9) + QStringLiteral(" s"));
        m_eventsTable->setItem(row, 0, timeItem);
        m_eventsTable->setItem(row, 1, makeItem(protocolTitle(event.protocol)));
        m_eventsTable->setItem(row, 2, makeItem(kindTitle(event.kind)));
        m_eventsTable->setItem(row, 3, makeItem(event.summary));
        m_eventsTable->setItem(row, 4, makeItem(event.detail));
        QTableWidgetItem *errorItem = makeItem(event.error ? QStringLiteral("是") : QString(),
                                               Qt::AlignHCenter | Qt::AlignVCenter);
        if (event.error) {
            errorItem->setForeground(errorForeground);
        }
        m_eventsTable->setItem(row, 5, errorItem);
        if (event.error) {
            for (int column = 0; column < 6; ++column) {
                if (QTableWidgetItem *item = m_eventsTable->item(row, column)) {
                    item->setBackground(errorBackground);
                }
            }
        }
    }
    m_eventsTable->setUpdatesEnabled(true);
}

BusDecodeConfig BusPane::configFromUi(QString *error) const
{
    BusDecodeConfig config;
    const int protocol = m_protocolCombo->currentData().toInt();
    if (protocol == int(BusProtocol::I2c)) {
        config.protocol = BusProtocol::I2c;
    } else if (protocol == int(BusProtocol::Spi)) {
        config.protocol = BusProtocol::Spi;
    } else {
        config.protocol = BusProtocol::Uart;
    }

    config.uart.channel = m_uartChannelCombo->currentData().toString();
    config.uart.baud = m_baudSpin->value();
    config.uart.dataBits = m_dataBitsCombo->currentData().toInt();
    const int parity = m_parityCombo->currentData().toInt();
    config.uart.parity = parity == int(UartParity::Even)
        ? UartParity::Even
        : (parity == int(UartParity::Odd) ? UartParity::Odd : UartParity::None);
    config.uart.stopBits = m_stopBitsCombo->currentData().toInt();

    config.i2c.scl = m_i2cSclCombo->currentData().toString();
    config.i2c.sda = m_i2cSdaCombo->currentData().toString();

    config.spi.sclk = m_spiSclkCombo->currentData().toString();
    config.spi.mosi = m_spiMosiCombo->currentData().toString();
    config.spi.miso = m_spiMisoCombo->currentData().toString();
    config.spi.cs = m_spiCsCombo->currentData().toString();
    const int mode = m_spiModeCombo->currentData().toInt();
    config.spi.cpol = (mode >> 1) & 1;
    config.spi.cpha = mode & 1;
    config.spi.bits = m_spiBitsSpin->value();
    config.spi.bitOrder = m_spiOrderCombo->currentData().toInt() == int(SpiBitOrder::LsbFirst)
        ? SpiBitOrder::LsbFirst
        : SpiBitOrder::MsbFirst;

    if (error != nullptr) {
        *error = validateDecodeConfig(config);
    }
    return config;
}

void BusPane::onOpen()
{
    try {
        const QString path = m_filePicker(this);
        if (path.isEmpty()) {
            return;
        }
        const CaptureFormat format = formatFromUi();
        QString error;
        if (!m_api.loadFile(path, format, &error)) {
            showError(error);
            return;
        }
        clearMessages();
        persistLastPath(path);
        persistFormat(format);
    } catch (...) {
        showError(QStringLiteral("打开文件失败：发生未知错误"));
    }
}

void BusPane::onDecode()
{
    try {
        QString error;
        BusDecodeRequest request;
        request.config = configFromUi(&error);
        if (!error.isEmpty()) {
            showError(error);
            return;
        }
        if (!m_api.decode(request, &error)) {
            showError(error);
            return;
        }
        clearMessages();
        persistSettings(request.config);
    } catch (...) {
        showError(QStringLiteral("解码请求失败：发生未知错误"));
    }
}

void BusPane::onExport()
{
    try {
        if (!m_snapshot || m_snapshot->events.isEmpty()) {
            showError(QStringLiteral("没有可导出的事件"));
            return;
        }
        const QString path = m_exportPicker(this, suggestedExportName());
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (!exportCsv(path, &error)) {
            showError(error);
            return;
        }
        persistLastExportDir(path);
        showNotice(QStringLiteral("已导出事件到 %1").arg(path));
    } catch (...) {
        showError(QStringLiteral("导出事件失败：发生未知错误"));
    }
}

bool BusPane::exportCsv(const QString &path, QString *error) const
{
    if (!m_snapshot || m_snapshot->events.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("没有可导出的事件");
        }
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error != nullptr) {
            *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        }
        return false;
    }
    QByteArray data;
    data.append("\xEF\xBB\xBF", 3); // UTF-8 BOM so Excel reads Chinese correctly
    data.append("time_s,protocol,kind,summary,detail,error\n");
    const int shown = std::min(int(m_snapshot->events.size()), kMaxShownEvents);
    for (int index = 0; index < shown; ++index) {
        const BusEvent &event = m_snapshot->events.at(index);
        const QStringList cells = {
            QString::number(event.time, 'f', 9),
            protocolKey(event.protocol),
            event.kind,
            event.summary,
            event.detail,
            event.error ? QStringLiteral("1") : QStringLiteral("0"),
        };
        QStringList escaped;
        escaped.reserve(cells.size());
        for (const QString &cell : cells) {
            escaped.append(csvEscape(cell));
        }
        data.append(escaped.join(QLatin1Char(',')).toUtf8());
        data.append('\n');
    }
    if (file.write(data) != data.size()) {
        if (error != nullptr) {
            *error = QStringLiteral("写入 %1 失败：%2").arg(path, file.errorString());
        }
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error != nullptr) {
            *error = QStringLiteral("写入 %1 失败：%2").arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

QString BusPane::suggestedExportName() const
{
    QString base = QStringLiteral("bus_events");
    if (m_snapshot && !m_snapshot->path.isEmpty()) {
        const QString stem = QFileInfo(m_snapshot->path).completeBaseName();
        if (!stem.isEmpty()) {
            base = stem + QStringLiteral("_events");
        }
    }
    return base + QStringLiteral(".csv");
}

QString BusPane::messageText() const
{
    return m_messageLabel->text();
}

QString BusPane::errorText() const
{
    return m_errorLabel->text();
}

QString BusPane::noticeText() const
{
    return m_noticeLabel->text();
}

void BusPane::showError(const QString &text)
{
    m_errorLabel->setText(text);
    m_errorLabel->show();
}

void BusPane::showNotice(const QString &text)
{
    m_noticeLabel->setText(text);
    m_noticeLabel->show();
}

void BusPane::clearMessages()
{
    m_errorLabel->clear();
    m_errorLabel->hide();
    m_noticeLabel->clear();
    m_noticeLabel->hide();
}

} // namespace egt::bus
