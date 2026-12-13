#include "tools/svd/presentation/SvdPane.h"

#include "core/Settings.h"
#include "tools/svd/domain/Numbers.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>

namespace egt::svd {
namespace {

const QString kLastPathKey = QStringLiteral("svd/lastPath");

const QColor kErrorColor(0xcf, 0x22, 0x2e);
const QColor kNoteColor(0x9a, 0x67, 0x00);
const QColor kOkColor(0x1a, 0x7f, 0x37);
const QColor kIdleColor(0x6e, 0x77, 0x81);

QLabel *coloredLabel(const QString &text, const QColor &color, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setWordWrap(true);
    QPalette palette = label->palette();
    palette.setColor(QPalette::WindowText, color);
    label->setPalette(palette);
    return label;
}

QTableWidget *makeTable(QWidget *parent, const QStringList &headers)
{
    auto *table = new QTableWidget(0, headers.size(), parent);
    table->setHorizontalHeaderLabels(headers);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->setWordWrap(false);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setHighlightSections(false);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

QTableWidgetItem *makeItem(const QString &text, const QString &tooltip = {})
{
    auto *item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    if (!tooltip.isEmpty()) {
        item->setToolTip(tooltip);
    }
    return item;
}

QString displayOrDash(const QString &text)
{
    return text.isEmpty() ? QStringLiteral("—") : text;
}

QString enumSummary(const Field &field)
{
    QStringList parts;
    QSet<QString> seen;
    int shown = 0;
    auto appendValues = [&](const QVector<EnumeratedValue> &values) {
        for (const EnumeratedValue &value : values) {
            const QString key = value.name + QLatin1Char('|')
                + (value.value.has_value() ? QString::number(*value.value) : QStringLiteral("-"));
            if (seen.contains(key)) {
                continue;
            }
            seen.insert(key);
            if (shown >= 4) {
                continue;
            }
            QString text = value.name;
            if (value.value.has_value()) {
                text += QLatin1Char('=');
                text += formatHexValue(*value.value, field.bitWidth());
            }
            parts.append(text);
            ++shown;
        }
    };
    appendValues(field.readValues);
    appendValues(field.writeValues);
    if (shown < seen.size()) {
        parts.append(QStringLiteral("…"));
    }
    if (field.writeConstraint.has_value()) {
        const WriteConstraint &constraint = *field.writeConstraint;
        if (constraint.useEnumeratedValues) {
            parts.append(QStringLiteral("仅枚举值"));
        } else if (constraint.rangeMin.has_value() || constraint.rangeMax.has_value()) {
            const QString minimum = constraint.rangeMin.has_value()
                ? QString::number(*constraint.rangeMin)
                : QStringLiteral("-");
            const QString maximum = constraint.rangeMax.has_value()
                ? QString::number(*constraint.rangeMax)
                : QStringLiteral("-");
            parts.append(QStringLiteral("范围 %1..%2").arg(minimum, maximum));
        }
    }
    return parts.isEmpty() ? QStringLiteral("—") : parts.join(QStringLiteral("; "));
}

QString enumTooltip(const Field &field)
{
    QStringList lines;
    if (!field.readValues.isEmpty()) {
        QStringList values;
        for (const EnumeratedValue &value : field.readValues) {
            values.append(value.value.has_value()
                              ? QStringLiteral("%1 = %2").arg(
                                    value.name, formatHexValue(*value.value, field.bitWidth()))
                              : value.name);
        }
        lines.append(QStringLiteral("读枚举：%1").arg(values.join(QStringLiteral(", "))));
    }
    if (!field.writeValues.isEmpty()) {
        QStringList values;
        for (const EnumeratedValue &value : field.writeValues) {
            values.append(value.value.has_value()
                              ? QStringLiteral("%1 = %2").arg(
                                    value.name, formatHexValue(*value.value, field.bitWidth()))
                              : value.name);
        }
        lines.append(QStringLiteral("写枚举：%1").arg(values.join(QStringLiteral(", "))));
    }
    if (!field.description.isEmpty()) {
        lines.prepend(field.description);
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

SvdPane::SvdPane(ISvdApi &api, ::Settings *settings, QWidget *parent, FilePicker filePicker)
    : QWidget(parent), m_api(api), m_settings(settings), m_filePicker(std::move(filePicker))
{
    buildUi();
}

SvdPane::~SvdPane() = default;

void SvdPane::onSnapshot(const SvdSnapshotPtr &snapshot)
{
    applySnapshot(snapshot);
}

void SvdPane::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *top = new QHBoxLayout;
    m_openButton = new QPushButton(QStringLiteral("打开 SVD…"), this);
    m_reloadButton = new QPushButton(QStringLiteral("重新载入"), this);
    m_sourceLabel = new QLabel(QStringLiteral("未载入文件"), this);
    m_sourceLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_sourceLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_statusLabel = coloredLabel(QStringLiteral("请打开 CMSIS-SVD 文件"), kIdleColor, this);
    m_statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    top->addWidget(m_openButton);
    top->addWidget(m_reloadButton);
    top->addWidget(m_sourceLabel, 1);
    top->addWidget(m_statusLabel);
    layout->addLayout(top);

    auto *filterRow = new QHBoxLayout;
    filterRow->addWidget(new QLabel(QStringLiteral("过滤外设："), this));
    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(QStringLiteral("按外设名或描述过滤"));
    m_filterEdit->setClearButtonEnabled(true);
    filterRow->addWidget(m_filterEdit, 1);
    layout->addLayout(filterRow);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    m_peripheralTree = new QTreeWidget(this);
    m_peripheralTree->setColumnCount(2);
    m_peripheralTree->setHeaderLabels({QStringLiteral("外设"), QStringLiteral("基地址")});
    m_peripheralTree->setRootIsDecorated(false);
    m_peripheralTree->setIndentation(0);
    m_peripheralTree->setAlternatingRowColors(true);
    m_peripheralTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_peripheralTree->setUniformRowHeights(true);
    m_peripheralTree->setColumnWidth(0, 150);
    splitter->addWidget(m_peripheralTree);

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(buildRegisterPage(), QStringLiteral("寄存器"));
    m_tabs->addTab(buildDecodePage(), QStringLiteral("值解码"));
    m_tabs->addTab(buildLookupPage(), QStringLiteral("地址查找"));
    m_tabs->addTab(buildDiffPage(), QStringLiteral("值对比"));
    splitter->addWidget(m_tabs);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({240, 900});
    layout->addWidget(splitter, 1);

    m_noticeLabel = coloredLabel(QString(), kNoteColor, this);
    m_noticeLabel->setVisible(false);
    layout->addWidget(m_noticeLabel);

    connect(m_openButton, &QPushButton::clicked, this, &SvdPane::onOpenClicked);
    connect(m_reloadButton, &QPushButton::clicked, this, &SvdPane::onReloadClicked);
    connect(m_filterEdit, &QLineEdit::textChanged, this, &SvdPane::onFilterChanged);
    connect(m_peripheralTree, &QTreeWidget::itemSelectionChanged, this,
            &SvdPane::onPeripheralSelectionChanged);
    connect(m_registerTable, &QTableWidget::itemSelectionChanged, this,
            &SvdPane::onRegisterSelectionChanged);
    connect(m_decodeButton, &QPushButton::clicked, this, &SvdPane::onDecodeClicked);
    connect(m_decodeInput, &QLineEdit::returnPressed, this, &SvdPane::onDecodeClicked);
    connect(m_lookupButton, &QPushButton::clicked, this, &SvdPane::onLookupClicked);
    connect(m_addressInput, &QLineEdit::returnPressed, this, &SvdPane::onLookupClicked);
    connect(m_lookupTable, &QTableWidget::cellDoubleClicked, this,
            &SvdPane::onAddressRowActivated);
    connect(m_diffButton, &QPushButton::clicked, this, &SvdPane::onDiffClicked);
    connect(m_diffOldInput, &QLineEdit::returnPressed, this, &SvdPane::onDiffClicked);
    connect(m_diffNewInput, &QLineEdit::returnPressed, this, &SvdPane::onDiffClicked);

    m_decodeButton->setEnabled(false);
    m_diffButton->setEnabled(false);
    m_reloadButton->setEnabled(false);

    if (m_settings != nullptr) {
        try {
            m_lastPath = m_settings->stringValue(kLastPathKey);
        } catch (...) {
            m_lastPath.clear();
        }
    }
    if (!m_lastPath.isEmpty()) {
        m_sourceLabel->setText(QStringLiteral("上次打开：%1").arg(QFileInfo(m_lastPath).fileName()));
        m_sourceLabel->setToolTip(m_lastPath);
        m_reloadButton->setEnabled(true);
        showStatus(QStringLiteral("点击「重新载入」打开上次文件，或选择新的 SVD 文件"));
    }
}

QWidget *SvdPane::buildRegisterPage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    m_registerNotice = coloredLabel(QString(), kNoteColor, page);
    m_registerNotice->setVisible(false);
    layout->addWidget(m_registerNotice);

    m_registerTable = makeTable(
        page, {QStringLiteral("寄存器"), QStringLiteral("偏移"), QStringLiteral("绝对地址"),
               QStringLiteral("大小"), QStringLiteral("访问"), QStringLiteral("复位值"),
               QStringLiteral("字段")});
    m_registerTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_registerTable->setColumnWidth(1, 90);
    m_registerTable->setColumnWidth(2, 110);
    m_registerTable->setColumnWidth(3, 80);
    m_registerTable->setColumnWidth(4, 110);
    m_registerTable->setColumnWidth(5, 120);
    m_registerTable->setColumnWidth(6, 70);

    m_fieldDetail = new QLabel(page);
    m_fieldDetail->setWordWrap(true);
    m_fieldDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_fieldDetail->setVisible(false);

    m_fieldTable = makeTable(
        page, {QStringLiteral("位"), QStringLiteral("字段"), QStringLiteral("访问"),
               QStringLiteral("枚举值"), QStringLiteral("描述")});
    m_fieldTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_fieldTable->setColumnWidth(1, 180);
    m_fieldTable->setColumnWidth(2, 100);
    m_fieldTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_fieldTable->setColumnWidth(4, 220);

    m_fieldNotice = coloredLabel(QString(), kNoteColor, page);
    m_fieldNotice->setVisible(false);

    auto *split = new QSplitter(Qt::Vertical, page);
    split->addWidget(m_registerTable);
    auto *fieldsBox = new QWidget(page);
    auto *fieldsLayout = new QVBoxLayout(fieldsBox);
    fieldsLayout->setContentsMargins(0, 0, 0, 0);
    fieldsLayout->setSpacing(4);
    auto *fieldsTitle = new QLabel(QStringLiteral("字段"), fieldsBox);
    QFont titleFont = fieldsTitle->font();
    titleFont.setBold(true);
    fieldsTitle->setFont(titleFont);
    fieldsLayout->addWidget(fieldsTitle);
    fieldsLayout->addWidget(m_fieldDetail);
    fieldsLayout->addWidget(m_fieldTable, 1);
    fieldsLayout->addWidget(m_fieldNotice);
    split->addWidget(fieldsBox);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 1);
    split->setSizes({280, 360});
    layout->addWidget(split, 1);
    return page;
}

QWidget *SvdPane::buildDecodePage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    m_decodeContext = new QLabel(QStringLiteral("未选择寄存器"), page);
    m_decodeContext->setWordWrap(true);
    m_decodeContext->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_decodeContext);

    auto *inputRow = new QHBoxLayout;
    inputRow->addWidget(new QLabel(QStringLiteral("寄存器值："), page));
    m_decodeInput = new QLineEdit(page);
    m_decodeInput->setPlaceholderText(QStringLiteral("0x1F 或 31"));
    inputRow->addWidget(m_decodeInput, 1);
    m_decodeButton = new QPushButton(QStringLiteral("解码"), page);
    inputRow->addWidget(m_decodeButton);
    layout->addLayout(inputRow);

    m_decodeSummary = new QLabel(page);
    m_decodeSummary->setWordWrap(true);
    m_decodeSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_decodeSummary);

    m_decodeTable = makeTable(
        page, {QStringLiteral("位"), QStringLiteral("字段"), QStringLiteral("原始值"),
               QStringLiteral("二进制"), QStringLiteral("含义"), QStringLiteral("描述")});
    m_decodeTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_decodeTable->setColumnWidth(1, 160);
    m_decodeTable->setColumnWidth(2, 90);
    m_decodeTable->setColumnWidth(3, 110);
    m_decodeTable->setColumnWidth(4, 150);
    m_decodeTable->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    layout->addWidget(m_decodeTable, 1);
    return page;
}

QWidget *SvdPane::buildLookupPage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto *inputRow = new QHBoxLayout;
    inputRow->addWidget(new QLabel(QStringLiteral("绝对地址："), page));
    m_addressInput = new QLineEdit(page);
    m_addressInput->setPlaceholderText(QStringLiteral("0x40020000"));
    inputRow->addWidget(m_addressInput, 1);
    m_lookupButton = new QPushButton(QStringLiteral("查找"), page);
    inputRow->addWidget(m_lookupButton);
    layout->addLayout(inputRow);

    m_lookupSummary = new QLabel(page);
    m_lookupSummary->setWordWrap(true);
    m_lookupSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_lookupSummary);

    m_lookupTable = makeTable(
        page, {QStringLiteral("类型"), QStringLiteral("外设"), QStringLiteral("寄存器"),
               QStringLiteral("绝对地址"), QStringLiteral("说明")});
    m_lookupTable->setColumnWidth(0, 80);
    m_lookupTable->setColumnWidth(1, 140);
    m_lookupTable->setColumnWidth(2, 220);
    m_lookupTable->setColumnWidth(3, 120);
    m_lookupTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    layout->addWidget(m_lookupTable, 1);
    return page;
}

QWidget *SvdPane::buildDiffPage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    m_diffContext = new QLabel(QStringLiteral("未选择寄存器"), page);
    m_diffContext->setWordWrap(true);
    m_diffContext->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_diffContext);

    auto *inputRow = new QHBoxLayout;
    inputRow->addWidget(new QLabel(QStringLiteral("旧值："), page));
    m_diffOldInput = new QLineEdit(page);
    m_diffOldInput->setPlaceholderText(QStringLiteral("0x0"));
    inputRow->addWidget(m_diffOldInput, 1);
    inputRow->addWidget(new QLabel(QStringLiteral("新值："), page));
    m_diffNewInput = new QLineEdit(page);
    m_diffNewInput->setPlaceholderText(QStringLiteral("0x1"));
    inputRow->addWidget(m_diffNewInput, 1);
    m_diffButton = new QPushButton(QStringLiteral("对比"), page);
    inputRow->addWidget(m_diffButton);
    layout->addLayout(inputRow);

    m_diffSummary = new QLabel(page);
    m_diffSummary->setWordWrap(true);
    m_diffSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_diffSummary);

    m_diffTable = makeTable(
        page, {QStringLiteral("位"), QStringLiteral("字段"), QStringLiteral("旧值"),
               QStringLiteral("新值"), QStringLiteral("旧含义"), QStringLiteral("新含义"),
               QStringLiteral("变化")});
    m_diffTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_diffTable->setColumnWidth(1, 160);
    m_diffTable->setColumnWidth(2, 90);
    m_diffTable->setColumnWidth(3, 90);
    m_diffTable->setColumnWidth(4, 140);
    m_diffTable->setColumnWidth(5, 140);
    m_diffTable->setColumnWidth(6, 60);
    layout->addWidget(m_diffTable, 1);
    return page;
}

void SvdPane::applySnapshot(const SvdSnapshotPtr &snapshot)
{
    try {
        if (!snapshot) {
            return;
        }
        m_snapshot = snapshot;

        if (snapshot->state == SvdSnapshot::State::Empty) {
            m_appliedDevice.reset();
            m_currentPeripheral.clear();
            m_currentRegister.clear();
            clearDeviceViews();
            m_sourceLabel->setText(QStringLiteral("未载入文件"));
            m_sourceLabel->setToolTip(QString());
            showStatus(QStringLiteral("请打开 CMSIS-SVD 文件"));
            updateNotices(*snapshot);
            return;
        }

        if (snapshot->state == SvdSnapshot::State::Loading) {
            const QString fileName = QFileInfo(snapshot->pendingPath).fileName();
            m_sourceLabel->setText(
                fileName.isEmpty() ? QStringLiteral("正在载入…")
                                   : QStringLiteral("正在载入：%1").arg(fileName));
            m_sourceLabel->setToolTip(snapshot->pendingPath);
            showStatus(QStringLiteral("正在读取并解析 SVD 文件…"));
            updateNotices(*snapshot);
            return;
        }

        if (snapshot->state == SvdSnapshot::State::Error) {
            showStatus(QStringLiteral("载入失败：%1").arg(snapshot->error), true);
            if (!snapshot->device) {
                m_appliedDevice.reset();
                m_currentPeripheral.clear();
                m_currentRegister.clear();
                clearDeviceViews();
                m_sourceLabel->setText(QStringLiteral("未载入文件"));
                m_sourceLabel->setToolTip(QString());
            } else if (m_appliedDevice != snapshot->device) {
                m_appliedDevice = snapshot->device;
                rebuildPeripherals(*snapshot->device);
            }
            updateNotices(*snapshot);
            return;
        }

        // Ready
        if (!snapshot->device) {
            showStatus(QStringLiteral("SVD 解析结果为空"), true);
            return;
        }
        m_sourceLabel->setText(QFileInfo(snapshot->sourcePath).fileName());
        m_sourceLabel->setToolTip(snapshot->sourcePath);
        showStatus(QStringLiteral("已载入 %1：%2 个外设，%3 个寄存器，%4 个字段")
                       .arg(snapshot->device->name)
                       .arg(snapshot->peripheralCount)
                       .arg(snapshot->registerCount)
                       .arg(snapshot->fieldCount));
        if (m_appliedDevice != snapshot->device) {
            m_appliedDevice = snapshot->device;
            rebuildPeripherals(*snapshot->device);
        }
        updateNotices(*snapshot);
        persistLastPath(snapshot->sourcePath);
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("更新 SVD 视图失败：%1").arg(QString::fromUtf8(error.what())),
                   true);
    } catch (...) {
        showStatus(QStringLiteral("更新 SVD 视图失败"), true);
    }
}

void SvdPane::rebuildPeripherals(const Device &device)
{
    const QString previousPeripheral = m_currentPeripheral;
    const QString previousRegister = m_currentRegister;

    {
        QSignalBlocker blocker(m_peripheralTree);
        m_peripheralTree->clear();

        const int limit = qMin(device.peripherals.size(), kMaxPeripheralRows);
        for (int i = 0; i < limit; ++i) {
            const Peripheral &peripheral = device.peripherals.at(i);
            auto *item = new QTreeWidgetItem(m_peripheralTree);
            item->setText(0, peripheral.name);
            item->setText(1, formatHexValue(peripheral.baseAddress, 32));
            item->setData(0, Qt::UserRole, peripheral.name);
            item->setData(0, Qt::UserRole + 1, peripheral.description);
            QString tooltip = peripheral.description;
            if (!peripheral.groupName.isEmpty()) {
                tooltip = QStringLiteral("%1\n分组：%2").arg(tooltip, peripheral.groupName);
            }
            if (!tooltip.isEmpty()) {
                item->setToolTip(0, tooltip);
                item->setToolTip(1, tooltip);
            }
        }
        if (device.peripherals.size() > limit) {
            auto *note = new QTreeWidgetItem(m_peripheralTree);
            note->setText(0, QStringLiteral("… 仅显示前 %1 个，共 %2 个外设")
                                 .arg(limit)
                                 .arg(device.peripherals.size()));
            note->setFirstColumnSpanned(true);
            note->setFlags(Qt::NoItemFlags);
        }
    }

    QTreeWidgetItem *target = nullptr;
    for (int i = 0; i < m_peripheralTree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = m_peripheralTree->topLevelItem(i);
        if (!(item->flags() & Qt::ItemIsEnabled)) {
            continue;
        }
        if (item->data(0, Qt::UserRole).toString() == previousPeripheral) {
            target = item;
            break;
        }
        if (target == nullptr) {
            target = item;
        }
    }
    if (target != nullptr) {
        m_peripheralTree->setCurrentItem(target);
    } else {
        m_currentPeripheral.clear();
        clearRegisterViews();
    }
    onFilterChanged(m_filterEdit->text());
    if (!previousRegister.isEmpty() && !previousPeripheral.isEmpty()) {
        selectRegister(previousPeripheral, previousRegister);
    }
}

void SvdPane::fillRegisters(const Peripheral &peripheral)
{
    QVector<const Register *> registers;
    registers.reserve(peripheral.registers.size());
    for (const Register &reg : peripheral.registers) {
        registers.append(&reg);
    }
    std::sort(registers.begin(), registers.end(),
              [](const Register *left, const Register *right) {
                  if (left->addressOffset != right->addressOffset) {
                      return left->addressOffset < right->addressOffset;
                  }
                  return left->name < right->name;
              });

    const int limit = qMin(registers.size(), kMaxRegisterRows);
    {
        QSignalBlocker blocker(m_registerTable);
        m_registerTable->setRowCount(limit);
        for (int row = 0; row < limit; ++row) {
            const Register &reg = *registers.at(row);
            const quint64 absolute = peripheral.baseAddress + reg.addressOffset;
            const int bits = registerSizeBits(reg);
            const QString name = reg.name;
            QTableWidgetItem *nameItem = makeItem(name, reg.description);
            nameItem->setData(Qt::UserRole, peripheral.name);
            nameItem->setData(Qt::UserRole + 1, reg.name);
            m_registerTable->setItem(row, 0, nameItem);
            m_registerTable->setItem(row, 1, makeItem(formatHexValue(reg.addressOffset, 32)));
            m_registerTable->setItem(row, 2, makeItem(formatHexValue(absolute, 32)));
            m_registerTable->setItem(row, 3,
                                     makeItem(QStringLiteral("%1 位").arg(bits)));
            m_registerTable->setItem(row, 4, makeItem(displayOrDash(reg.access)));
            m_registerTable->setItem(
                row, 5,
                makeItem(reg.resetValue.has_value() ? formatHexValue(*reg.resetValue, bits)
                                                    : QStringLiteral("—")));
            m_registerTable->setItem(
                row, 6,
                makeItem(reg.fieldsTruncated
                             ? QStringLiteral("%1+").arg(reg.fields.size())
                             : QString::number(reg.fields.size())));
        }
    }

    m_registerNotice->setText(
        peripheral.registers.size() > limit
            ? QStringLiteral("该外设共有 %1 个寄存器，仅显示前 %2 个。")
                  .arg(peripheral.registers.size())
                  .arg(limit)
            : QString());
    m_registerNotice->setVisible(peripheral.registers.size() > limit);

    if (m_registerTable->rowCount() > 0) {
        m_registerTable->selectRow(0);
    } else {
        m_currentRegister.clear();
        clearRegisterViews();
        m_decodeContext->setText(QStringLiteral("该外设没有寄存器定义"));
        m_diffContext->setText(QStringLiteral("该外设没有寄存器定义"));
    }
    onRegisterSelectionChanged();
}

void SvdPane::fillFields(const Register &reg)
{
    QVector<const Field *> fields;
    fields.reserve(reg.fields.size());
    for (const Field &field : reg.fields) {
        fields.append(&field);
    }
    std::sort(fields.begin(), fields.end(), [](const Field *left, const Field *right) {
        return left->lsb < right->lsb;
    });

    const int limit = qMin(fields.size(), kMaxFieldRows);
    {
        QSignalBlocker blocker(m_fieldTable);
        m_fieldTable->setRowCount(limit);
        for (int row = 0; row < limit; ++row) {
            const Field &field = *fields.at(row);
            m_fieldTable->setItem(row, 0, makeItem(field.bitRangeText()));
            m_fieldTable->setItem(row, 1, makeItem(field.name, field.description));
            m_fieldTable->setItem(row, 2, makeItem(displayOrDash(field.access)));
            m_fieldTable->setItem(row, 3, makeItem(enumSummary(field), enumTooltip(field)));
            m_fieldTable->setItem(row, 4, makeItem(field.description));
        }
    }

    QStringList notices;
    if (reg.fieldsTruncated) {
        notices.append(QStringLiteral("字段展开已达到上限，部分字段未载入。"));
    }
    if (fields.size() > limit) {
        notices.append(
            QStringLiteral("该寄存器共有 %1 个字段，仅显示前 %2 个。").arg(fields.size()).arg(limit));
    }
    m_fieldNotice->setText(notices.join(QLatin1Char('\n')));
    m_fieldNotice->setVisible(!notices.isEmpty());
    m_fieldDetail->setText(reg.description.isEmpty() ? QStringLiteral("—") : reg.description);
    m_fieldDetail->setVisible(true);
}

void SvdPane::clearRegisterViews()
{
    {
        QSignalBlocker blocker(m_fieldTable);
        m_fieldTable->setRowCount(0);
    }
    m_fieldNotice->clear();
    m_fieldNotice->setVisible(false);
    m_fieldDetail->clear();
    m_fieldDetail->setVisible(false);

    m_decodeContext->setText(QStringLiteral("未选择寄存器"));
    m_decodeSummary->clear();
    m_decodeTable->setRowCount(0);
    m_decodeButton->setEnabled(false);

    m_diffContext->setText(QStringLiteral("未选择寄存器"));
    m_diffSummary->clear();
    m_diffTable->setRowCount(0);
    m_diffButton->setEnabled(false);
    m_currentRegister.clear();
}

void SvdPane::clearDeviceViews()
{
    {
        QSignalBlocker blocker(m_peripheralTree);
        m_peripheralTree->clear();
    }
    {
        QSignalBlocker blocker(m_registerTable);
        m_registerTable->setRowCount(0);
    }
    m_registerNotice->clear();
    m_registerNotice->setVisible(false);
    clearRegisterViews();
    m_lookupSummary->clear();
    m_lookupTable->setRowCount(0);
}

void SvdPane::updateNotices(const SvdSnapshot &snapshot)
{
    QStringList notices;
    if (snapshot.truncatedArrayCount > 0) {
        QString text = QStringLiteral("展开已截断：%1 项受上限影响")
                           .arg(snapshot.truncatedArrayCount);
        if (!snapshot.truncatedArrays.isEmpty()) {
            text += QStringLiteral("（%1").arg(snapshot.truncatedArrays.join(QStringLiteral(", ")));
            if (snapshot.truncatedArrayCount > quint64(snapshot.truncatedArrays.size())) {
                text += QStringLiteral(" 等");
            }
            text += QStringLiteral("）");
        }
        notices.append(text);
    }
    m_noticeLabel->setText(notices.join(QLatin1Char('\n')));
    m_noticeLabel->setVisible(!notices.isEmpty());
}

void SvdPane::showStatus(const QString &text, bool error)
{
    m_statusLabel->setText(text);
    QPalette palette = m_statusLabel->palette();
    palette.setColor(QPalette::WindowText, error ? kErrorColor : kOkColor);
    m_statusLabel->setPalette(palette);
}

QString SvdPane::statusText() const
{
    return m_statusLabel->text();
}

void SvdPane::onOpenClicked()
{
    try {
        QString path;
        if (m_filePicker) {
            path = m_filePicker(this);
        } else {
            const QString start = m_lastPath.isEmpty()
                ? QString()
                : QFileInfo(m_lastPath).absolutePath();
            path = QFileDialog::getOpenFileName(
                this, QStringLiteral("打开 CMSIS-SVD 文件"), start,
                QStringLiteral("SVD 文件 (*.svd *.xml);;所有文件 (*)"));
        }
        if (path.isEmpty()) {
            return;
        }
        openPath(path);
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("打开文件失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("打开文件失败"), true);
    }
}

void SvdPane::onReloadClicked()
{
    try {
        QString path = m_lastPath;
        if (path.isEmpty() && m_snapshot) {
            path = m_snapshot->sourcePath;
        }
        if (path.isEmpty()) {
            showStatus(QStringLiteral("没有可重新载入的文件"), true);
            return;
        }
        openPath(path);
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("重新载入失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("重新载入失败"), true);
    }
}

void SvdPane::openPath(const QString &path)
{
    try {
        if (path.trimmed().isEmpty()) {
            showStatus(QStringLiteral("SVD 文件路径不能为空"), true);
            return;
        }
        QString error;
        if (!m_api.load(path, &error)) {
            showStatus(error.isEmpty() ? QStringLiteral("无法打开 SVD 文件") : error, true);
            return;
        }
        showStatus(QStringLiteral("正在读取并解析 SVD 文件…"));
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("载入 SVD 失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("载入 SVD 失败"), true);
    }
}

void SvdPane::persistLastPath(const QString &path)
{
    if (path.isEmpty()) {
        return;
    }
    m_lastPath = path;
    m_reloadButton->setEnabled(true);
    if (m_settings == nullptr) {
        return;
    }
    try {
        if (m_settings->stringValue(kLastPathKey) != path) {
            m_settings->setValue(kLastPathKey, path);
            m_settings->sync();
        }
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("保存上次文件路径失败：%1")
                       .arg(QString::fromUtf8(error.what())),
                   true);
    } catch (...) {
        showStatus(QStringLiteral("保存上次文件路径失败"), true);
    }
}

void SvdPane::onFilterChanged(const QString &text)
{
    try {
        const QString needle = text.trimmed();
        for (int i = 0; i < m_peripheralTree->topLevelItemCount(); ++i) {
            QTreeWidgetItem *item = m_peripheralTree->topLevelItem(i);
            if (!(item->flags() & Qt::ItemIsEnabled)) {
                item->setHidden(!needle.isEmpty());
                continue;
            }
            const QString haystack = item->data(0, Qt::UserRole).toString()
                + QLatin1Char('\n') + item->data(0, Qt::UserRole + 1).toString();
            item->setHidden(!needle.isEmpty()
                            && !haystack.contains(needle, Qt::CaseInsensitive));
        }
    } catch (...) {
        showStatus(QStringLiteral("过滤外设失败"), true);
    }
}

void SvdPane::onPeripheralSelectionChanged()
{
    try {
        const QList<QTreeWidgetItem *> selected = m_peripheralTree->selectedItems();
        if (selected.isEmpty()) {
            m_currentPeripheral.clear();
            {
                QSignalBlocker blocker(m_registerTable);
                m_registerTable->setRowCount(0);
            }
            m_registerNotice->clear();
            m_registerNotice->setVisible(false);
            clearRegisterViews();
            return;
        }
        const QString peripheralName = selected.first()->data(0, Qt::UserRole).toString();
        if (peripheralName.isEmpty()) {
            return;
        }
        if (!m_snapshot || !m_snapshot->device) {
            return;
        }
        const Peripheral *peripheral = m_snapshot->device->peripheralByName(peripheralName);
        if (peripheral == nullptr) {
            return;
        }
        m_currentPeripheral = peripheralName;
        fillRegisters(*peripheral);
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("读取外设失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("读取外设失败"), true);
    }
}

void SvdPane::onRegisterSelectionChanged()
{
    try {
        QString peripheralName;
        QString registerName;
        if (!currentRegister(&peripheralName, &registerName)) {
            clearRegisterViews();
            return;
        }
        if (!m_snapshot || !m_snapshot->device) {
            return;
        }
        const Peripheral *peripheral = m_snapshot->device->peripheralByName(peripheralName);
        if (peripheral == nullptr) {
            return;
        }
        const Register *reg = peripheral->registerByName(registerName);
        if (reg == nullptr) {
            return;
        }
        m_currentPeripheral = peripheralName;
        const bool changed = m_currentRegister != reg->name;
        m_currentRegister = reg->name;
        fillFields(*reg);
        applyRegisterContext(*reg);
        if (changed) {
            m_decodeInput->clear();
            m_decodeSummary->clear();
            m_decodeTable->setRowCount(0);
            m_diffOldInput->clear();
            m_diffNewInput->clear();
            m_diffSummary->clear();
            m_diffTable->setRowCount(0);
        }
        m_decodeButton->setEnabled(true);
        m_diffButton->setEnabled(true);
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("读取寄存器失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("读取寄存器失败"), true);
    }
}

void SvdPane::applyRegisterContext(const Register &reg)
{
    QString absolute;
    if (m_snapshot && m_snapshot->device) {
        if (const Peripheral *peripheral =
                m_snapshot->device->peripheralByName(m_currentPeripheral)) {
            absolute = formatHexValue(peripheral->baseAddress + reg.addressOffset, 32);
        }
    }
    const QString context = QStringLiteral("%1 / %2 @ %3")
                                .arg(m_currentPeripheral, reg.name, absolute);
    m_decodeContext->setText(context);
    m_decodeContext->setToolTip(context);
    m_diffContext->setText(context);
    m_diffContext->setToolTip(context);

    const int bits = registerSizeBits(reg);
    const QString resetText = reg.resetValue.has_value()
        ? formatHexValue(*reg.resetValue, bits)
        : QString();
    if (m_decodeInput->text().isEmpty()) {
        m_decodeInput->setText(resetText);
    }
    if (m_diffOldInput->text().isEmpty()) {
        m_diffOldInput->setText(resetText);
    }
}

bool SvdPane::currentRegister(QString *peripheral, QString *reg) const
{
    if (m_registerTable == nullptr) {
        return false;
    }
    const QList<QTableWidgetItem *> selected = m_registerTable->selectedItems();
    if (selected.isEmpty()) {
        return false;
    }
    QTableWidgetItem *first = m_registerTable->item(selected.first()->row(), 0);
    if (first == nullptr) {
        return false;
    }
    const QString peripheralName = first->data(Qt::UserRole).toString();
    const QString registerName = first->data(Qt::UserRole + 1).toString();
    if (peripheralName.isEmpty() || registerName.isEmpty()) {
        return false;
    }
    if (peripheral != nullptr) {
        *peripheral = peripheralName;
    }
    if (reg != nullptr) {
        *reg = registerName;
    }
    return true;
}

void SvdPane::selectRegister(const QString &peripheral, const QString &reg)
{
    if (peripheral.isEmpty()) {
        return;
    }
    if (!m_filterEdit->text().isEmpty()) {
        m_filterEdit->clear();
    }
    QTreeWidgetItem *target = nullptr;
    for (int i = 0; i < m_peripheralTree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = m_peripheralTree->topLevelItem(i);
        if (item->data(0, Qt::UserRole).toString() == peripheral) {
            target = item;
            break;
        }
    }
    if (target == nullptr) {
        showStatus(QStringLiteral("找不到外设“%1”").arg(peripheral), true);
        return;
    }
    m_peripheralTree->setCurrentItem(target);
    onPeripheralSelectionChanged();
    for (int row = 0; row < m_registerTable->rowCount(); ++row) {
        QTableWidgetItem *item = m_registerTable->item(row, 0);
        if (item != nullptr && item->data(Qt::UserRole + 1).toString() == reg) {
            m_registerTable->selectRow(row);
            m_tabs->setCurrentIndex(0);
            return;
        }
    }
    showStatus(QStringLiteral("寄存器“%1”不在当前显示范围内").arg(reg), false);
}

void SvdPane::onDecodeClicked()
{
    try {
        QString peripheral;
        QString reg;
        if (!currentRegister(&peripheral, &reg)) {
            showStatus(QStringLiteral("请先选择一个寄存器"), true);
            return;
        }
        const DecodeOutcome outcome = m_api.decode(peripheral, reg, m_decodeInput->text());
        if (!outcome.ok) {
            m_decodeSummary->setText(QStringLiteral("解码失败"));
            m_decodeTable->setRowCount(0);
            showStatus(outcome.error, true);
            return;
        }
        const RegisterDecode &decoded = outcome.value;
        const int limit = qMin(decoded.fields.size(), kMaxDecodeRows);
        {
            QSignalBlocker blocker(m_decodeTable);
            m_decodeTable->setRowCount(limit);
            for (int row = 0; row < limit; ++row) {
                const FieldDecode &field = decoded.fields.at(row);
                m_decodeTable->setItem(row, 0, makeItem(field.bits));
                m_decodeTable->setItem(row, 1, makeItem(field.name));
                m_decodeTable->setItem(row, 2, makeItem(field.hex));
                m_decodeTable->setItem(row, 3, makeItem(field.binary));
                m_decodeTable->setItem(row, 4, makeItem(displayOrDash(field.meaning)));
                m_decodeTable->setItem(row, 5, makeItem(field.meaningDescription));
            }
        }
        QString summary = QStringLiteral("%1 · %2 位 · 访问 %3 · 未覆盖位 %4")
                              .arg(decoded.valueHex)
                              .arg(decoded.sizeBits)
                              .arg(displayOrDash(decoded.access))
                              .arg(formatHexValue(decoded.unmappedMask, decoded.sizeBits));
        if (decoded.unmappedValue != 0) {
            summary += QStringLiteral("（值 %1）")
                           .arg(formatHexValue(decoded.unmappedValue, decoded.sizeBits));
        }
        if (decoded.fields.size() > limit) {
            summary += QStringLiteral("；仅显示前 %1 / %2 个字段").arg(limit).arg(decoded.fields.size());
        }
        m_decodeSummary->setText(summary);
        showStatus(QStringLiteral("解码完成：%1 个字段，其中 %2 个非零")
                       .arg(decoded.fields.size())
                       .arg(int(std::count_if(decoded.fields.begin(), decoded.fields.end(),
                                              [](const FieldDecode &field) {
                                                  return field.isSet;
                                              }))));
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("解码失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("解码失败"), true);
    }
}

void SvdPane::onLookupClicked()
{
    try {
        const AddressOutcome outcome = m_api.lookupAddress(m_addressInput->text());
        if (!outcome.ok) {
            m_lookupSummary->setText(QStringLiteral("查找失败"));
            m_lookupTable->setRowCount(0);
            showStatus(outcome.error, true);
            return;
        }
        if (outcome.hits.isEmpty()) {
            m_lookupSummary->setText(QStringLiteral("未命中任何外设地址块或寄存器"));
            m_lookupTable->setRowCount(0);
            showStatus(QStringLiteral("地址未命中"), false);
            return;
        }
        const int limit = qMin(outcome.hits.size(), kMaxLookupRows);
        {
            QSignalBlocker blocker(m_lookupTable);
            m_lookupTable->setRowCount(limit);
            for (int row = 0; row < limit; ++row) {
                const AddressHit &hit = outcome.hits.at(row);
                const bool isRegister = hit.kind == AddressHitKind::Register;
                QTableWidgetItem *typeItem =
                    makeItem(isRegister ? QStringLiteral("寄存器") : QStringLiteral("地址块"));
                typeItem->setData(Qt::UserRole, hit.peripheral);
                typeItem->setData(Qt::UserRole + 1,
                                  isRegister ? hit.registerName : QString());
                typeItem->setData(Qt::UserRole + 2, isRegister ? 1 : 0);
                m_lookupTable->setItem(row, 0, typeItem);
                m_lookupTable->setItem(row, 1, makeItem(hit.peripheral));
                m_lookupTable->setItem(
                    row, 2,
                    makeItem(isRegister ? hit.registerName : QStringLiteral("—")));
                m_lookupTable->setItem(
                    row, 3, makeItem(formatHexValue(hit.absoluteAddress, 32)));
                QString note;
                if (isRegister) {
                    note = QStringLiteral("寄存器内偏移 %1 字节，大小 %2 位")
                               .arg(hit.offsetInRegister)
                               .arg(hit.registerSizeBits);
                } else {
                    note = QStringLiteral("大小 %1，用途 %2。%3")
                               .arg(formatHexValue(hit.blockSize, 32), hit.blockUsage, hit.note);
                }
                m_lookupTable->setItem(row, 4, makeItem(note));
            }
        }
        if (outcome.withinAddressBlockOnly) {
            m_lookupSummary->setText(
                QStringLiteral("命中 %1 个外设地址块（未命中已知寄存器）").arg(outcome.hits.size()));
        } else {
            m_lookupSummary->setText(
                QStringLiteral("命中 %1 个寄存器").arg(outcome.hits.size()));
        }
        if (outcome.hits.size() > limit) {
            m_lookupSummary->setText(m_lookupSummary->text()
                                     + QStringLiteral("；仅显示前 %1 个").arg(limit));
        }
        showStatus(QStringLiteral("地址查找完成：%1 个结果").arg(outcome.hits.size()));
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("地址查找失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("地址查找失败"), true);
    }
}

void SvdPane::onAddressRowActivated(int row, int column)
{
    Q_UNUSED(column)
    try {
        QTableWidgetItem *typeItem = m_lookupTable->item(row, 0);
        if (typeItem == nullptr) {
            return;
        }
        const QString peripheral = typeItem->data(Qt::UserRole).toString();
        const QString reg = typeItem->data(Qt::UserRole + 1).toString();
        if (!reg.isEmpty()) {
            selectRegister(peripheral, reg);
        } else if (!peripheral.isEmpty()) {
            if (!m_filterEdit->text().isEmpty()) {
                m_filterEdit->clear();
            }
            for (int i = 0; i < m_peripheralTree->topLevelItemCount(); ++i) {
                QTreeWidgetItem *item = m_peripheralTree->topLevelItem(i);
                if (item->data(0, Qt::UserRole).toString() == peripheral) {
                    m_peripheralTree->setCurrentItem(item);
                    break;
                }
            }
        }
    } catch (...) {
        showStatus(QStringLiteral("跳转到地址命中项失败"), true);
    }
}

void SvdPane::onDiffClicked()
{
    try {
        QString peripheral;
        QString reg;
        if (!currentRegister(&peripheral, &reg)) {
            showStatus(QStringLiteral("请先选择一个寄存器"), true);
            return;
        }
        const DiffOutcome outcome =
            m_api.diff(peripheral, reg, m_diffOldInput->text(), m_diffNewInput->text());
        if (!outcome.ok) {
            m_diffSummary->setText(QStringLiteral("对比失败"));
            m_diffTable->setRowCount(0);
            showStatus(outcome.error, true);
            return;
        }
        const ValueDiff &diff = outcome.value;
        const int total = diff.changed.size() + diff.unchanged.size();
        const int limit = qMin(total, kMaxDiffRows);
        {
            QSignalBlocker blocker(m_diffTable);
            m_diffTable->setRowCount(limit);
            int row = 0;
            for (const FieldChange &change : diff.changed) {
                if (row >= limit) {
                    break;
                }
                m_diffTable->setItem(row, 0, makeItem(change.bits));
                m_diffTable->setItem(row, 1, makeItem(change.name));
                m_diffTable->setItem(row, 2, makeItem(formatHexValue(change.oldRaw, 0)));
                m_diffTable->setItem(row, 3, makeItem(formatHexValue(change.newRaw, 0)));
                m_diffTable->setItem(row, 4, makeItem(displayOrDash(change.oldMeaning)));
                m_diffTable->setItem(row, 5, makeItem(displayOrDash(change.newMeaning)));
                QTableWidgetItem *changedItem = makeItem(QStringLiteral("是"));
                changedItem->setForeground(QBrush(kErrorColor));
                m_diffTable->setItem(row, 6, changedItem);
                ++row;
            }
            for (const FieldSame &same : diff.unchanged) {
                if (row >= limit) {
                    break;
                }
                m_diffTable->setItem(row, 0, makeItem(same.bits));
                m_diffTable->setItem(row, 1, makeItem(same.name));
                m_diffTable->setItem(row, 2, makeItem(formatHexValue(same.value, 0)));
                m_diffTable->setItem(row, 3, makeItem(formatHexValue(same.value, 0)));
                m_diffTable->setItem(row, 4, makeItem(QStringLiteral("—")));
                m_diffTable->setItem(row, 5, makeItem(QStringLiteral("—")));
                m_diffTable->setItem(row, 6, makeItem(QStringLiteral("否")));
                ++row;
            }
        }
        QString summary =
            QStringLiteral("%1 → %2；%3 个字段变化，%4 个字段未变；原始差异 %5；未覆盖位差异 %6")
                .arg(diff.oldHex, diff.newHex)
                .arg(diff.changed.size())
                .arg(diff.unchanged.size())
                .arg(formatHexValue(diff.rawDiff, 0))
                .arg(formatHexValue(diff.unmappedDiff, 0));
        if (total > limit) {
            summary += QStringLiteral("；仅显示前 %1 / %2 个字段").arg(limit).arg(total);
        }
        m_diffSummary->setText(summary);
        showStatus(QStringLiteral("对比完成：%1 个字段变化").arg(diff.changed.size()));
    } catch (const std::exception &error) {
        showStatus(QStringLiteral("值对比失败：%1").arg(QString::fromUtf8(error.what())), true);
    } catch (...) {
        showStatus(QStringLiteral("值对比失败"), true);
    }
}

} // namespace egt::svd
