#include "tools/firmware/presentation/pane.h"

#include "tools/firmware/application/facade.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>
#include <limits>

namespace egt::firmware {
namespace {

const QColor kErrorColor(0xcf, 0x22, 0x2e);
const QColor kNoteColor(0x9a, 0x67, 0x00);
const QColor kEmptyColor(0x6e, 0x77, 0x81);
//: Growth is the release-check warning; shrinkage is the good news. Neither
//: colour is the only carrier: every status cell also says "↑ 增长" / "↓ 缩小".
const QColor kGrowColor(0xcf, 0x22, 0x2e);
const QColor kShrinkColor(0x1a, 0x7f, 0x37);

const QString kElfFileFilter = QStringLiteral("ELF 文件 (*.elf *.axf *.out *.o);;所有文件 (*)");
const QString kMapFileFilter = QStringLiteral("MAP 文件 (*.map *.txt);;所有文件 (*)");

QLabel *styledLabel(const QString &text, const QColor &color)
{
    auto *label = new QLabel(text);
    label->setWordWrap(false);
    QPalette palette = label->palette();
    palette.setColor(QPalette::WindowText, color);
    label->setPalette(palette);
    return label;
}

QLabel *valueLabel()
{
    auto *label = new QLabel(QStringLiteral("—"));
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

/// A table cell that sorts by the number it shows, not by its text.
class NumberTableItem final : public QTableWidgetItem {
public:
    NumberTableItem(const QString &text, qint64 number)
        : QTableWidgetItem(text)
        , m_number(number)
    {
    }

    bool operator<(const QTableWidgetItem &other) const override
    {
        if (const auto *number = dynamic_cast<const NumberTableItem *>(&other)) {
            return m_number < number->m_number;
        }
        return QTableWidgetItem::operator<(other);
    }

private:
    qint64 m_number = 0;
};

QTableWidget *makeTable(const QStringList &columns)
{
    auto *table = new QTableWidget(0, columns.size());
    table->setHorizontalHeaderLabels(columns);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    QHeaderView *header = table->horizontalHeader();
    header->setStretchLastSection(true);
    header->setSectionResizeMode(QHeaderView::ResizeToContents);
    header->setSectionResizeMode(columns.size() - 1, QHeaderView::Stretch);
    return table;
}

QTableWidgetItem *item(const QString &text)
{
    auto *cell = new QTableWidgetItem(text);
    cell->setToolTip(text);
    return cell;
}

QString groupDigits(quint64 value)
{
    QString text = QString::number(value);
    for (int index = text.size() - 3; index > 0; index -= 3) {
        text.insert(index, QLatin1Char(','));
    }
    return text;
}

QTableWidgetItem *deltaItem(std::optional<qint64> value)
{
    const qint64 sortValue = value ? *value : std::numeric_limits<qint64>::min();
    auto *cell = new NumberTableItem(formatDelta(value), sortValue);
    cell->setToolTip(formatDelta(value));
    if (value && *value != 0) {
        cell->setForeground(QBrush(*value > 0 ? kGrowColor : kShrinkColor));
    }
    return cell;
}

QString statusText(DeltaStatus status)
{
    switch (status) {
    case DeltaStatus::Added:
        return QStringLiteral("＋ 新增");
    case DeltaStatus::Removed:
        return QStringLiteral("－ 删除");
    case DeltaStatus::Grown:
        return QStringLiteral("↑ 增长");
    case DeltaStatus::Shrunk:
        return QStringLiteral("↓ 缩小");
    case DeltaStatus::Same:
        return QStringLiteral("＝ 不变");
    }
    return deltaStatusName(status);
}

QTableWidgetItem *statusItem(DeltaStatus status)
{
    auto *cell = item(statusText(status));
    if (status == DeltaStatus::Added || status == DeltaStatus::Grown) {
        cell->setForeground(QBrush(kGrowColor));
    } else if (status == DeltaStatus::Removed || status == DeltaStatus::Shrunk) {
        cell->setForeground(QBrush(kShrinkColor));
    }
    return cell;
}

QString totalLabel(const QString &name)
{
    if (name == QLatin1String("alloc")) {
        return QStringLiteral("ALLOC 合计");
    }
    if (name == QLatin1String("code")) {
        return QStringLiteral("代码（EXEC）");
    }
    if (name == QLatin1String("data")) {
        return QStringLiteral("数据（可写）");
    }
    if (name == QLatin1String("bss")) {
        return QStringLiteral("BSS（NOBITS）");
    }
    if (name == QLatin1String("total")) {
        return QStringLiteral("段合计");
    }
    return name;
}

QString describeMachine(const ElfReport &report)
{
    if (!report.machineDetail.isEmpty()) {
        return QStringLiteral("%1（%2）").arg(report.machine, report.machineDetail);
    }
    return report.machine;
}

QString describeSymbolSections(const ElfReport &report)
{
    if (report.symbolSections.isEmpty()) {
        return QStringLiteral("—");
    }
    QStringList parts;
    const int count = std::min<int>(5, static_cast<int>(report.symbolSections.size()));
    for (int index = 0; index < count; ++index) {
        const SectionSize &section = report.symbolSections.at(index);
        parts.append(QStringLiteral("%1 %2（%3 个）")
                         .arg(section.name, formatSize(section.symbolBytes))
                         .arg(section.symbolCount));
    }
    return parts.join(QStringLiteral(" · "));
}

QString pickFile(QWidget *parent, const QString &title, const QString &filter)
{
    const QString path = QFileDialog::getOpenFileName(parent, title, QString(), filter);
    return path;
}

} // namespace

QString formatHex(quint64 value)
{
    const int width = value <= 0xFFFFFFFFULL ? 8 : 16;
    return QStringLiteral("0x")
        + QString::number(value, 16).toUpper().rightJustified(width, QLatin1Char('0'));
}

QString formatSize(std::optional<quint64> value)
{
    if (!value) {
        return QStringLiteral("—");
    }
    return groupDigits(*value) + QStringLiteral(" B");
}

QString formatDelta(std::optional<qint64> value)
{
    if (!value) {
        return QStringLiteral("—");
    }
    if (*value > 0) {
        return QStringLiteral("+") + groupDigits(static_cast<quint64>(*value)) + QStringLiteral(" B");
    }
    if (*value < 0) {
        return QStringLiteral("-") + groupDigits(static_cast<quint64>(-*value)) + QStringLiteral(" B");
    }
    return QStringLiteral("0 B");
}

QString formatFlags(const QStringList &names)
{
    return names.isEmpty() ? QStringLiteral("—") : names.join(QLatin1Char('|'));
}

FirmwarePane::FirmwarePane(IFirmwareApi &api, QWidget *parent)
    : FirmwarePane(api, Pickers{}, parent)
{
}

FirmwarePane::FirmwarePane(IFirmwareApi &api, Pickers pickers, QWidget *parent)
    : QWidget(parent)
    , m_api(api)
    , m_elfPicker(std::move(pickers.elf))
    , m_mapPicker(std::move(pickers.map))
    , m_baselinePicker(std::move(pickers.baseline))
{
    if (!m_elfPicker) {
        m_elfPicker = [](QWidget *widget) {
            return pickFile(widget, QStringLiteral("打开 ELF 文件"), kElfFileFilter);
        };
    }
    if (!m_mapPicker) {
        m_mapPicker = [](QWidget *widget) {
            return pickFile(widget, QStringLiteral("打开 MAP 文件"), kMapFileFilter);
        };
    }
    buildUi();
    showEmpty();
}

FirmwarePane::~FirmwarePane() = default;

void FirmwarePane::buildUi()
{
    m_openElfButton = new QPushButton(QStringLiteral("打开 ELF…"));
    connect(m_openElfButton, &QPushButton::clicked, this, &FirmwarePane::onOpenElf);
    m_openMapButton = new QPushButton(QStringLiteral("打开 MAP…"));
    connect(m_openMapButton, &QPushButton::clicked, this, &FirmwarePane::onOpenMap);
    m_compareButton = new QPushButton(QStringLiteral("对比基线…"));
    connect(m_compareButton, &QPushButton::clicked, this, &FirmwarePane::onCompare);
    m_clearBaselineButton = new QPushButton(QStringLiteral("清除基线"));
    connect(m_clearBaselineButton, &QPushButton::clicked, this, &FirmwarePane::onClearBaseline);
    m_compareButton->setEnabled(false);
    m_clearBaselineButton->setEnabled(false);

    m_sourceLabel = new QLabel(QStringLiteral("未加载文件"));
    m_sourceLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_statusLabel = new QLabel(QString());
    m_errorLabel = styledLabel(QString(), kErrorColor);
    m_errorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *topRow = new QHBoxLayout();
    topRow->addWidget(m_openElfButton);
    topRow->addWidget(m_openMapButton);
    topRow->addWidget(m_compareButton);
    topRow->addWidget(m_clearBaselineButton);
    topRow->addSpacing(8);
    topRow->addWidget(m_sourceLabel, 1);
    topRow->addWidget(m_statusLabel);

    m_tabs = new QTabWidget();
    m_tabs->addTab(buildOverviewPage(), QStringLiteral("概览"));
    m_tabs->addTab(buildMemoryPage(), QStringLiteral("内存"));
    m_tabs->addTab(buildSymbolsPage(), QStringLiteral("符号"));
    m_tabs->addTab(buildComparePage(), QStringLiteral("对比"));

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(topRow);
    layout->addWidget(m_errorLabel);
    layout->addWidget(m_tabs, 1);
}

QWidget *FirmwarePane::buildOverviewPage()
{
    auto *page = new QWidget();
    auto *layout = new QVBoxLayout(page);
    m_overviewEmpty = styledLabel(
        QStringLiteral("尚未加载文件。点击上方「打开 ELF…」或「打开 MAP…」选择一个编译产物。"),
        kEmptyColor);
    m_overviewEmpty->setWordWrap(true);
    layout->addWidget(m_overviewEmpty);

    m_overviewContent = new QWidget();
    auto *content = new QVBoxLayout(m_overviewContent);
    auto *form = new QFormLayout();
    m_kindValue = valueLabel();
    m_machineValue = valueLabel();
    m_typeValue = valueLabel();
    m_entryValue = valueLabel();
    m_classValue = valueLabel();
    m_flagsValue = valueLabel();
    m_osabiValue = valueLabel();
    m_buildIdValue = valueLabel();
    m_buildIdValue->setWordWrap(true);
    m_pathValue = valueLabel();
    m_pathValue->setWordWrap(true);
    m_countsValue = valueLabel();
    m_allocValue = valueLabel();
    m_symbolSectionsValue = valueLabel();
    m_symbolSectionsValue->setWordWrap(true);
    const QList<std::pair<QString, QLabel *>> rows{
        {QStringLiteral("来源"), m_kindValue},
        {QStringLiteral("机器"), m_machineValue},
        {QStringLiteral("文件类型"), m_typeValue},
        {QStringLiteral("入口地址"), m_entryValue},
        {QStringLiteral("位宽 / 字节序"), m_classValue},
        {QStringLiteral("标志"), m_flagsValue},
        {QStringLiteral("OS ABI"), m_osabiValue},
        {QStringLiteral("Build ID"), m_buildIdValue},
        {QStringLiteral("文件路径"), m_pathValue},
        {QStringLiteral("统计"), m_countsValue},
        {QStringLiteral("ALLOC 合计"), m_allocValue},
        {QStringLiteral("符号占用 Top 节"), m_symbolSectionsValue},
    };
    for (const auto &[title, value] : rows) {
        form->addRow(new QLabel(title), value);
    }
    content->addLayout(form);
    content->addWidget(new QLabel(QStringLiteral("Top 符号（按大小）")));
    m_topTable = makeTable({QStringLiteral("名称"), QStringLiteral("大小"), QStringLiteral("所在节")});
    m_topTable->setMaximumHeight(190);
    content->addWidget(m_topTable, 1);
    layout->addWidget(m_overviewContent, 1);
    return page;
}

QWidget *FirmwarePane::buildMemoryPage()
{
    auto *page = new QWidget();
    auto *layout = new QVBoxLayout(page);
    m_memoryEmpty = styledLabel(QStringLiteral("尚未加载文件，没有内存布局可显示。"), kEmptyColor);
    m_memoryEmpty->setWordWrap(true);
    layout->addWidget(m_memoryEmpty);

    m_memoryContent = new QWidget();
    auto *content = new QVBoxLayout(m_memoryContent);
    content->addWidget(new QLabel(QStringLiteral("节 / 内存区域")));
    m_memoryTable = makeTable({QStringLiteral("名称"),
                               QStringLiteral("类型"),
                               QStringLiteral("地址"),
                               QStringLiteral("大小"),
                               QStringLiteral("权限 / 属性")});
    content->addWidget(m_memoryTable, 1);
    m_segmentLabel = new QLabel(QStringLiteral("程序头"));
    m_segmentTable = makeTable({QStringLiteral("#"),
                                QStringLiteral("类型"),
                                QStringLiteral("偏移"),
                                QStringLiteral("虚拟地址"),
                                QStringLiteral("物理地址"),
                                QStringLiteral("文件大小"),
                                QStringLiteral("内存大小"),
                                QStringLiteral("权限")});
    content->addWidget(m_segmentLabel);
    content->addWidget(m_segmentTable, 1);
    layout->addWidget(m_memoryContent, 1);
    return page;
}

QWidget *FirmwarePane::buildSymbolsPage()
{
    auto *page = new QWidget();
    auto *layout = new QVBoxLayout(page);
    m_symbolsEmpty = styledLabel(QStringLiteral("尚未加载文件，没有符号可显示。"), kEmptyColor);
    m_symbolsEmpty->setWordWrap(true);
    layout->addWidget(m_symbolsEmpty);

    m_symbolsContent = new QWidget();
    auto *content = new QVBoxLayout(m_symbolsContent);
    auto *filterRow = new QHBoxLayout();
    filterRow->addWidget(new QLabel(QStringLiteral("过滤")));
    m_filterEdit = new QLineEdit();
    m_filterEdit->setPlaceholderText(QStringLiteral("按名称过滤…"));
    connect(m_filterEdit, &QLineEdit::textChanged, this, &FirmwarePane::onFilterChanged);
    m_symbolCountLabel = new QLabel(QStringLiteral("共 0 个符号"));
    filterRow->addWidget(m_filterEdit, 1);
    filterRow->addWidget(m_symbolCountLabel);
    content->addLayout(filterRow);
    m_symbolNoteLabel = styledLabel(QString(), kNoteColor);
    m_symbolNoteLabel->setWordWrap(true);
    content->addWidget(m_symbolNoteLabel);
    m_symbolTable = makeTable({QStringLiteral("名称"),
                               QStringLiteral("地址"),
                               QStringLiteral("大小"),
                               QStringLiteral("类型"),
                               QStringLiteral("绑定"),
                               QStringLiteral("所在节")});
    m_symbolTable->setSortingEnabled(true);
    content->addWidget(m_symbolTable, 1);
    layout->addWidget(m_symbolsContent, 1);
    return page;
}

QWidget *FirmwarePane::buildComparePage()
{
    auto *page = new QWidget();
    auto *layout = new QVBoxLayout(page);
    m_compareEmpty = styledLabel(QStringLiteral("先加载当前固件，再选择基线。"), kEmptyColor);
    m_compareEmpty->setWordWrap(true);
    layout->addWidget(m_compareEmpty);

    m_compareContent = new QWidget();
    auto *content = new QVBoxLayout(m_compareContent);
    auto *sources = new QFormLayout();
    m_diffCurrentValue = valueLabel();
    m_diffCurrentValue->setWordWrap(true);
    m_diffBaselineValue = valueLabel();
    m_diffBaselineValue->setWordWrap(true);
    sources->addRow(new QLabel(QStringLiteral("当前固件")), m_diffCurrentValue);
    sources->addRow(new QLabel(QStringLiteral("基线")), m_diffBaselineValue);
    content->addLayout(sources);

    m_diffCountsLabel = new QLabel(QString());
    m_diffCountsLabel->setWordWrap(true);
    content->addWidget(m_diffCountsLabel);

    content->addWidget(new QLabel(QStringLiteral("总量对比")));
    m_diffTotalsTable = makeTable({QStringLiteral("总量"),
                                   QStringLiteral("基线"),
                                   QStringLiteral("当前"),
                                   QStringLiteral("变化")});
    m_diffTotalsTable->setMaximumHeight(150);
    content->addWidget(m_diffTotalsTable);

    content->addWidget(new QLabel(QStringLiteral("Top 增长符号")));
    m_diffTopTable = makeTable({QStringLiteral("名称"), QStringLiteral("增长")});
    m_diffTopTable->setMaximumHeight(150);
    content->addWidget(m_diffTopTable);

    content->addWidget(new QLabel(QStringLiteral("段变化")));
    m_diffSectionTable = makeTable({QStringLiteral("名称"),
                                    QStringLiteral("基线"),
                                    QStringLiteral("当前"),
                                    QStringLiteral("变化"),
                                    QStringLiteral("状态")});
    m_diffSectionTable->setMaximumHeight(220);
    content->addWidget(m_diffSectionTable);

    auto *filterRow = new QHBoxLayout();
    filterRow->addWidget(new QLabel(QStringLiteral("符号过滤")));
    m_diffFilterEdit = new QLineEdit();
    m_diffFilterEdit->setPlaceholderText(QStringLiteral("按名称过滤…"));
    connect(m_diffFilterEdit, &QLineEdit::textChanged, this, &FirmwarePane::onDiffFilterChanged);
    m_diffSymbolCountLabel = new QLabel(QStringLiteral("共 0 个符号"));
    filterRow->addWidget(m_diffFilterEdit, 1);
    filterRow->addWidget(m_diffSymbolCountLabel);
    content->addLayout(filterRow);
    m_diffSymbolNoteLabel = styledLabel(QString(), kNoteColor);
    m_diffSymbolNoteLabel->setWordWrap(true);
    content->addWidget(m_diffSymbolNoteLabel);
    m_diffSymbolTable = makeTable({QStringLiteral("名称"),
                                   QStringLiteral("基线大小"),
                                   QStringLiteral("当前大小"),
                                   QStringLiteral("变化"),
                                   QStringLiteral("状态")});
    m_diffSymbolTable->setSortingEnabled(true);
    content->addWidget(m_diffSymbolTable, 1);

    layout->addWidget(m_compareContent, 1);
    return page;
}

// ---- user actions ---------------------------------------------------------------------

void FirmwarePane::onOpenElf()
{
    pickAndLoad(QStringLiteral("elf"), m_elfPicker);
}

void FirmwarePane::onOpenMap()
{
    pickAndLoad(QStringLiteral("map"), m_mapPicker);
}

void FirmwarePane::pickAndLoad(const QString &kind, const FilePicker &picker)
{
    // This runs inside a Qt slot: no exception may escape (an unhandled one
    // would end the process).
    try {
        const QString path = picker ? picker(this) : QString();
        if (path.isEmpty()) {
            return;
        }
        requestLoad(kind, path);
    } catch (const std::exception &exc) {
        const QString detail = QString::fromUtf8(exc.what());
        showError(detail.isEmpty() ? QStringLiteral("打开文件失败")
                                   : QStringLiteral("打开文件失败：%1").arg(detail));
    } catch (...) {
        showError(QStringLiteral("打开文件失败"));
    }
}

void FirmwarePane::requestLoad(const QString &kind, const QString &path)
{
    clearError();
    m_statusLabel->setText(QStringLiteral("正在读取…"));
    try {
        QString error;
        const bool ok = kind == QLatin1String("elf") ? m_api.loadElf(path, &error)
                                                     : m_api.loadMap(path, &error);
        if (!ok) {
            m_statusLabel->clear();
            showError(error.isEmpty() ? QStringLiteral("无法读取文件") : error);
        }
    } catch (const std::exception &exc) {
        m_statusLabel->clear();
        const QString detail = QString::fromUtf8(exc.what());
        showError(detail.isEmpty() ? QStringLiteral("无法读取文件") : detail);
    } catch (...) {
        m_statusLabel->clear();
        showError(QStringLiteral("无法读取文件"));
    }
}

void FirmwarePane::onFilterChanged()
{
    try {
        renderSymbols();
    } catch (...) {
        showError(QStringLiteral("过滤符号失败（详见日志）"));
    }
}

void FirmwarePane::onDiffFilterChanged()
{
    try {
        renderDiffSymbols();
    } catch (...) {
        showError(QStringLiteral("过滤对比符号失败（详见日志）"));
    }
}

void FirmwarePane::onCompare()
{
    // Runs inside a Qt slot: no exception may escape the process.
    try {
        QString path;
        if (m_baselinePicker) {
            path = m_baselinePicker(this);
        } else {
            // The production chooser follows the kind of the current file.
            const bool isMap = m_snapshot.sourceKind
                && *m_snapshot.sourceKind == QLatin1String("map");
            path = pickFile(this,
                            QStringLiteral("选择基线固件"),
                            isMap ? kMapFileFilter : kElfFileFilter);
        }
        if (path.isEmpty()) {
            return;
        }
        clearError();
        m_statusLabel->setText(QStringLiteral("正在读取基线…"));
        QString error;
        if (!m_api.compare(path, &error)) {
            m_statusLabel->clear();
            showError(error.isEmpty() ? QStringLiteral("读取基线失败")
                                      : QStringLiteral("读取基线失败：%1").arg(error));
        }
    } catch (const std::exception &exc) {
        m_statusLabel->clear();
        const QString detail = QString::fromUtf8(exc.what());
        showError(detail.isEmpty() ? QStringLiteral("读取基线失败")
                                   : QStringLiteral("读取基线失败：%1").arg(detail));
    } catch (...) {
        m_statusLabel->clear();
        showError(QStringLiteral("读取基线失败"));
    }
}

void FirmwarePane::onClearBaseline()
{
    try {
        QString error;
        if (!m_api.clearBaseline(&error)) {
            showError(error.isEmpty() ? QStringLiteral("清除基线失败") : error);
            return;
        }
        m_statusLabel->clear();
        clearError();
    } catch (const std::exception &exc) {
        const QString detail = QString::fromUtf8(exc.what());
        showError(detail.isEmpty() ? QStringLiteral("清除基线失败") : detail);
    } catch (...) {
        showError(QStringLiteral("清除基线失败"));
    }
}

// ---- state in -------------------------------------------------------------------------

void FirmwarePane::applySnapshot(const FirmwareSnapshot &snapshot)
{
    try {
        // The bridge delivers in order, but the module also reads the current
        // snapshot directly after subscribing; never let that newer read be
        // overwritten by a stale queued state.
        if (snapshot.revision < m_snapshot.revision) {
            return;
        }
        m_snapshot = snapshot;
        if (snapshot.error) {
            showError(*snapshot.error);
        } else {
            clearError();
        }
        updateSource(snapshot);
        updateActions(snapshot);
        if (snapshot.elf) {
            applyElf(*snapshot.elf);
        } else if (snapshot.map) {
            applyMap(*snapshot.map);
        } else {
            showEmpty();
        }
        applyDiff(snapshot);
    } catch (...) {
        showError(QStringLiteral("显示固件信息失败（详见日志）"));
    }
}

void FirmwarePane::onSnapshotsDropped(int count)
{
    if (!m_snapshot.loading) {
        m_statusLabel->setText(QStringLiteral("界面落后：已丢弃 %1 个过期状态").arg(count));
    }
}

void FirmwarePane::updateActions(const FirmwareSnapshot &snapshot)
{
    const bool hasCurrent = static_cast<bool>(snapshot.elf) || static_cast<bool>(snapshot.map);
    m_compareButton->setEnabled(hasCurrent && !snapshot.loading);
    m_clearBaselineButton->setEnabled(snapshot.baselinePath.has_value() && !snapshot.loading);
}

void FirmwarePane::updateSource(const FirmwareSnapshot &snapshot)
{
    if (snapshot.loading) {
        if (snapshot.pendingBaseline) {
            // The current file stays on screen; only the baseline is read.
            m_statusLabel->setText(QStringLiteral("正在读取基线…"));
            return;
        }
        m_statusLabel->setText(QStringLiteral("正在读取…"));
        if (snapshot.pendingPath) {
            m_sourceLabel->setText(QStringLiteral("正在读取：%1").arg(*snapshot.pendingPath));
            m_sourceLabel->setToolTip(*snapshot.pendingPath);
        }
        return;
    }
    m_statusLabel->clear();
    if (snapshot.sourcePath) {
        const bool isElf = snapshot.sourceKind && *snapshot.sourceKind == QLatin1String("elf");
        m_sourceLabel->setText(
            QStringLiteral("%1：%2").arg(isElf ? QStringLiteral("ELF") : QStringLiteral("MAP"),
                                        *snapshot.sourcePath));
        m_sourceLabel->setToolTip(*snapshot.sourcePath);
    } else {
        m_sourceLabel->setText(QStringLiteral("未加载文件"));
        m_sourceLabel->setToolTip(QString());
    }
}

// ---- overview -------------------------------------------------------------------------

void FirmwarePane::applyElf(const ElfReport &report)
{
    m_overviewEmpty->hide();
    m_overviewContent->show();
    m_kindValue->setText(QStringLiteral("ELF"));
    m_machineValue->setText(describeMachine(report));
    m_typeValue->setText(report.fileType);
    m_entryValue->setText(formatHex(report.entry));
    const QString endian = report.endian == QLatin1String("little") ? QStringLiteral("小端")
                                                                   : QStringLiteral("大端");
    m_classValue->setText(QStringLiteral("%1 位 / %2").arg(report.classBits).arg(endian));
    m_flagsValue->setText(QStringLiteral("0x%1").arg(QString::number(report.flags, 16).toUpper()));
    m_osabiValue->setText(report.osabi);
    m_buildIdValue->setText(report.buildId ? *report.buildId : QStringLiteral("（无）"));
    m_pathValue->setText(report.path.isEmpty() ? QStringLiteral("—") : report.path);
    m_countsValue->setText(
        QStringLiteral("节 %1 · 段 %2 · 符号 %3 · 函数 %4 · 对象 %5")
            .arg(report.sections.size())
            .arg(report.segments.size())
            .arg(report.symbols.size())
            .arg(report.functionCount)
            .arg(report.objectCount));
    m_allocValue->setText(
        QStringLiteral("%1（%2 个节中带 ALLOC 的部分）")
            .arg(formatSize(report.allocBytes))
            .arg(report.sections.size()));
    m_symbolSectionsValue->setText(describeSymbolSections(report));
    fillTopElf(report.topSymbols);
    fillMemoryElf(report);

    m_elfSymbols = report.symbols;
    m_mapSymbols.clear();
    m_symbolKind = QStringLiteral("elf");
    m_symbolsEmpty->hide();
    m_symbolsContent->show();
    {
        QSignalBlocker blocker(m_filterEdit);
        m_filterEdit->clear();
    }
    renderSymbols();
}

void FirmwarePane::applyMap(const MapReport &report)
{
    m_overviewEmpty->hide();
    m_overviewContent->show();
    m_kindValue->setText(QStringLiteral("MAP（GNU ld）"));
    m_machineValue->setText(QStringLiteral("—"));
    m_typeValue->setText(QStringLiteral("GNU ld map"));
    m_entryValue->setText(QStringLiteral("—"));
    m_classValue->setText(QStringLiteral("—"));
    m_flagsValue->setText(QStringLiteral("—"));
    m_osabiValue->setText(QStringLiteral("—"));
    m_buildIdValue->setText(QStringLiteral("—"));
    m_pathValue->setText(report.path.isEmpty() ? QStringLiteral("—") : report.path);
    m_countsValue->setText(
        QStringLiteral("内存区域 %1 · 段 %2 · 符号 %3")
            .arg(report.regions.size())
            .arg(report.sections.size())
            .arg(report.symbols.size()));
    m_allocValue->setText(QStringLiteral("段合计 %1").arg(formatSize(report.totalSectionSize)));
    m_symbolSectionsValue->setText(QStringLiteral("—"));
    fillTopMap(report.topSymbols);
    fillMemoryMap(report);

    m_elfSymbols.clear();
    m_mapSymbols = report.symbols;
    m_symbolKind = QStringLiteral("map");
    m_symbolsEmpty->hide();
    m_symbolsContent->show();
    {
        QSignalBlocker blocker(m_filterEdit);
        m_filterEdit->clear();
    }
    renderSymbols();
}

void FirmwarePane::fillTopElf(const QList<ElfSymbol> &symbols)
{
    const int count = std::min<int>(kTopSymbolLimit, static_cast<int>(symbols.size()));
    m_topTable->setRowCount(0);
    m_topTable->setRowCount(count);
    for (int row = 0; row < count; ++row) {
        const ElfSymbol &symbol = symbols.at(row);
        m_topTable->setItem(row, 0, item(symbol.name));
        m_topTable->setItem(row,
                            1,
                            new NumberTableItem(formatSize(symbol.size),
                                                static_cast<qint64>(symbol.size)));
        m_topTable->setItem(row,
                            2,
                            item(symbol.sectionName.isEmpty() ? QStringLiteral("—")
                                                              : symbol.sectionName));
    }
}

void FirmwarePane::fillTopMap(const QList<MapSymbol> &symbols)
{
    const int count = std::min<int>(kTopSymbolLimit, static_cast<int>(symbols.size()));
    m_topTable->setRowCount(0);
    m_topTable->setRowCount(count);
    for (int row = 0; row < count; ++row) {
        const MapSymbol &symbol = symbols.at(row);
        m_topTable->setItem(row, 0, item(symbol.name));
        m_topTable->setItem(row,
                            1,
                            new NumberTableItem(formatSize(symbol.size),
                                                symbol.size ? static_cast<qint64>(*symbol.size)
                                                            : -1));
        m_topTable->setItem(row, 2, item(symbol.section.value_or(QStringLiteral("—"))));
    }
}

// ---- memory ---------------------------------------------------------------------------

void FirmwarePane::fillMemoryElf(const ElfReport &report)
{
    QList<const ElfSection *> sections;
    for (const ElfSection &section : report.sections) {
        if (section.index > 0) {
            sections.append(&section);
        }
    }
    m_memoryTable->setRowCount(0);
    m_memoryTable->setRowCount(sections.size());
    for (int row = 0; row < sections.size(); ++row) {
        const ElfSection &section = *sections.at(row);
        m_memoryTable->setItem(row,
                               0,
                               item(section.name.isEmpty()
                                        ? QStringLiteral("<%1>").arg(section.index)
                                        : section.name));
        m_memoryTable->setItem(row, 1, item(section.typeName));
        m_memoryTable->setItem(row,
                               2,
                               new NumberTableItem(formatHex(section.addr),
                                                   static_cast<qint64>(section.addr)));
        m_memoryTable->setItem(row,
                               3,
                               new NumberTableItem(formatSize(section.size),
                                                   static_cast<qint64>(section.size)));
        m_memoryTable->setItem(row, 4, item(formatFlags(section.flagsNames)));
    }

    const QList<ElfSegment> &segments = report.segments;
    m_segmentLabel->setText(QStringLiteral("程序头（%1 项）").arg(segments.size()));
    const bool hasSegments = !segments.isEmpty();
    m_segmentLabel->setVisible(hasSegments);
    m_segmentTable->setVisible(hasSegments);
    m_segmentTable->setRowCount(0);
    m_segmentTable->setRowCount(segments.size());
    for (int row = 0; row < segments.size(); ++row) {
        const ElfSegment &segment = segments.at(row);
        m_segmentTable->setItem(row, 0, new NumberTableItem(QString::number(segment.index),
                                                            segment.index));
        m_segmentTable->setItem(row, 1, item(segment.typeName));
        m_segmentTable->setItem(row,
                                2,
                                new NumberTableItem(formatHex(segment.offset),
                                                    static_cast<qint64>(segment.offset)));
        m_segmentTable->setItem(row,
                                3,
                                new NumberTableItem(formatHex(segment.vaddr),
                                                    static_cast<qint64>(segment.vaddr)));
        m_segmentTable->setItem(row,
                                4,
                                new NumberTableItem(formatHex(segment.paddr),
                                                    static_cast<qint64>(segment.paddr)));
        m_segmentTable->setItem(row,
                                5,
                                new NumberTableItem(formatSize(segment.filesz),
                                                    static_cast<qint64>(segment.filesz)));
        m_segmentTable->setItem(row,
                                6,
                                new NumberTableItem(formatSize(segment.memsz),
                                                    static_cast<qint64>(segment.memsz)));
        m_segmentTable->setItem(row, 7, item(formatFlags(segment.flagsNames)));
    }

    m_memoryContent->show();
    m_memoryEmpty->setVisible(sections.isEmpty() && segments.isEmpty());
}

void FirmwarePane::fillMemoryMap(const MapReport &report)
{
    struct Row {
        QString name;
        QString kind;
        quint64 address = 0;
        quint64 size = 0;
        QString attributes;
    };
    QList<Row> rows;
    for (const MemoryRegion &region : report.regions) {
        rows.append(Row{region.name,
                        QStringLiteral("内存区域"),
                        region.origin,
                        region.length,
                        region.attributes.isEmpty() ? QStringLiteral("—")
                                                    : region.attributes});
    }
    for (const MapSection &section : report.sections) {
        rows.append(Row{section.name, QStringLiteral("段"), section.address, section.size,
                        QStringLiteral("—")});
    }
    m_memoryTable->setRowCount(0);
    m_memoryTable->setRowCount(rows.size());
    for (int row = 0; row < rows.size(); ++row) {
        const Row &values = rows.at(row);
        m_memoryTable->setItem(row, 0, item(values.name));
        m_memoryTable->setItem(row, 1, item(values.kind));
        m_memoryTable->setItem(row,
                               2,
                               new NumberTableItem(formatHex(values.address),
                                                   static_cast<qint64>(values.address)));
        m_memoryTable->setItem(row,
                               3,
                               new NumberTableItem(formatSize(values.size),
                                                   static_cast<qint64>(values.size)));
        m_memoryTable->setItem(row, 4, item(values.attributes));
    }
    m_segmentLabel->hide();
    m_segmentTable->hide();
    m_segmentTable->setRowCount(0);
    m_memoryContent->show();
    m_memoryEmpty->setVisible(rows.isEmpty());
}

// ---- symbols --------------------------------------------------------------------------

void FirmwarePane::renderSymbols()
{
    const QString query = m_filterEdit->text().trimmed().toLower();
    const bool isElf = m_symbolKind == QLatin1String("elf");
    const int total = isElf ? static_cast<int>(m_elfSymbols.size())
                            : static_cast<int>(m_mapSymbols.size());

    auto matches = [&query](const QString &name) {
        return query.isEmpty() || name.toLower().contains(query);
    };

    int filtered = 0;
    if (isElf) {
        for (const ElfSymbol &symbol : m_elfSymbols) {
            if (matches(symbol.name)) {
                ++filtered;
            }
        }
    } else {
        for (const MapSymbol &symbol : m_mapSymbols) {
            if (matches(symbol.name)) {
                ++filtered;
            }
        }
    }
    const int shown = std::min(filtered, kSymbolRowLimit);

    m_symbolTable->setSortingEnabled(false);
    m_symbolTable->setRowCount(0);
    m_symbolTable->setRowCount(shown);
    int row = 0;
    if (isElf) {
        for (const ElfSymbol &symbol : m_elfSymbols) {
            if (row >= shown) {
                break;
            }
            if (matches(symbol.name)) {
                fillSymbolRowElf(row, symbol);
                ++row;
            }
        }
    } else {
        for (const MapSymbol &symbol : m_mapSymbols) {
            if (row >= shown) {
                break;
            }
            if (matches(symbol.name)) {
                fillSymbolRowMap(row, symbol);
                ++row;
            }
        }
    }
    m_symbolTable->setSortingEnabled(true);

    if (!query.isEmpty()) {
        m_symbolCountLabel->setText(
            QStringLiteral("显示 %1 / %2（共 %3 个符号）").arg(shown).arg(filtered).arg(total));
    } else {
        m_symbolCountLabel->setText(QStringLiteral("共 %1 个符号").arg(total));
    }

    if (filtered > kSymbolRowLimit) {
        m_symbolNoteLabel->setText(
            QStringLiteral("结果超过 %1 行，只显示前 %1 行；请用名称过滤缩小范围。")
                .arg(kSymbolRowLimit));
    } else if (total == 0) {
        m_symbolNoteLabel->setText(QStringLiteral("该文件没有可显示的符号。"));
    } else if (!query.isEmpty() && filtered == 0) {
        m_symbolNoteLabel->setText(QStringLiteral("没有名称匹配的符号。"));
    } else {
        m_symbolNoteLabel->clear();
    }
}

void FirmwarePane::fillSymbolRowElf(int row, const ElfSymbol &symbol)
{
    m_symbolTable->setItem(row, 0, item(symbol.name));
    m_symbolTable->setItem(row,
                           1,
                           new NumberTableItem(formatHex(symbol.value),
                                               static_cast<qint64>(symbol.value)));
    m_symbolTable->setItem(row,
                           2,
                           new NumberTableItem(formatSize(symbol.size),
                                               static_cast<qint64>(symbol.size)));
    m_symbolTable->setItem(row, 3, item(symbol.typeName));
    m_symbolTable->setItem(row, 4, item(symbol.bindName));
    m_symbolTable->setItem(row,
                           5,
                           item(symbol.sectionName.isEmpty() ? QStringLiteral("—")
                                                             : symbol.sectionName));
}

void FirmwarePane::fillSymbolRowMap(int row, const MapSymbol &symbol)
{
    m_symbolTable->setItem(row, 0, item(symbol.name));
    m_symbolTable->setItem(row,
                           1,
                           new NumberTableItem(formatHex(symbol.address),
                                               static_cast<qint64>(symbol.address)));
    m_symbolTable->setItem(row,
                           2,
                           new NumberTableItem(formatSize(symbol.size),
                                               symbol.size ? static_cast<qint64>(*symbol.size)
                                                           : -1));
    m_symbolTable->setItem(row, 3, item(QStringLiteral("—")));
    m_symbolTable->setItem(row, 4, item(QStringLiteral("—")));
    m_symbolTable->setItem(row, 5, item(symbol.section.value_or(QStringLiteral("—"))));
}

// ---- comparison -----------------------------------------------------------------------

void FirmwarePane::applyDiff(const FirmwareSnapshot &snapshot)
{
    if (!snapshot.diff) {
        clearDiff();
        const bool hasCurrent = static_cast<bool>(snapshot.elf) || static_cast<bool>(snapshot.map);
        m_compareEmpty->setText(
            hasCurrent
                ? QStringLiteral("已加载当前固件；点击上方「对比基线…」选择要比较的基线文件。")
                : QStringLiteral("先加载当前固件，再选择基线。"));
        m_compareEmpty->show();
        m_compareContent->hide();
        return;
    }
    m_compareEmpty->hide();
    m_compareContent->show();
    fillDiff(*snapshot.diff, snapshot);
}

void FirmwarePane::clearDiff()
{
    m_diffSymbols.clear();
    for (QTableWidget *table : {m_diffTotalsTable, m_diffTopTable, m_diffSectionTable,
                                m_diffSymbolTable}) {
        table->setRowCount(0);
    }
    m_diffCountsLabel->clear();
    m_diffSymbolCountLabel->setText(QStringLiteral("共 0 个符号"));
    m_diffSymbolNoteLabel->clear();
    m_diffCurrentValue->setText(QStringLiteral("—"));
    m_diffBaselineValue->setText(QStringLiteral("—"));
}

void FirmwarePane::fillDiff(const FirmwareDiff &diff, const FirmwareSnapshot &snapshot)
{
    const QString current = snapshot.sourcePath && !snapshot.sourcePath->isEmpty()
        ? *snapshot.sourcePath
        : (diff.summary.currentPath.isEmpty() ? QStringLiteral("—") : diff.summary.currentPath);
    const QString baseline = snapshot.baselinePath && !snapshot.baselinePath->isEmpty()
        ? *snapshot.baselinePath
        : (diff.summary.baselinePath.isEmpty() ? QStringLiteral("—") : diff.summary.baselinePath);
    m_diffCurrentValue->setText(current);
    m_diffCurrentValue->setToolTip(current);
    m_diffBaselineValue->setText(baseline);
    m_diffBaselineValue->setToolTip(baseline);

    const SymbolCounts counts = diff.summary.symbolCounts;
    m_diffCountsLabel->setText(
        QStringLiteral("符号：新增 %1 · 删除 %2 · 增长 %3 · 缩小 %4 · 不变 %5")
            .arg(counts.added)
            .arg(counts.removed)
            .arg(counts.grown)
            .arg(counts.shrunk)
            .arg(counts.same));
    fillTotals(diff.summary.totals);
    fillTopGrowth(diff.summary.topGrowth);
    fillSectionDeltas(diff.sections);

    m_diffSymbols = diff.symbols;
    {
        QSignalBlocker blocker(m_diffFilterEdit);
        m_diffFilterEdit->clear();
    }
    renderDiffSymbols();
}

void FirmwarePane::fillTotals(const QList<TotalDelta> &totals)
{
    m_diffTotalsTable->setRowCount(0);
    m_diffTotalsTable->setRowCount(totals.size());
    for (int row = 0; row < totals.size(); ++row) {
        const TotalDelta &total = totals.at(row);
        m_diffTotalsTable->setItem(row, 0, item(totalLabel(total.name)));
        m_diffTotalsTable->setItem(row,
                                   1,
                                   new NumberTableItem(formatSize(total.baseline),
                                                       static_cast<qint64>(total.baseline)));
        m_diffTotalsTable->setItem(row,
                                   2,
                                   new NumberTableItem(formatSize(total.current),
                                                       static_cast<qint64>(total.current)));
        m_diffTotalsTable->setItem(row, 3, deltaItem(total.delta));
    }
}

void FirmwarePane::fillTopGrowth(const QList<SymbolDelta> &symbols)
{
    m_diffTopTable->setRowCount(0);
    m_diffTopTable->setRowCount(symbols.size());
    for (int row = 0; row < symbols.size(); ++row) {
        const SymbolDelta &symbol = symbols.at(row);
        m_diffTopTable->setItem(row, 0, item(symbol.name));
        m_diffTopTable->setItem(row, 1, deltaItem(symbol.delta));
    }
}

void FirmwarePane::fillSectionDeltas(const QList<SectionDelta> &sections)
{
    m_diffSectionTable->setRowCount(0);
    m_diffSectionTable->setRowCount(sections.size());
    for (int row = 0; row < sections.size(); ++row) {
        const SectionDelta &section = sections.at(row);
        m_diffSectionTable->setItem(row, 0, item(section.name));
        m_diffSectionTable->setItem(
            row,
            1,
            new NumberTableItem(formatSize(section.baselineSize),
                                static_cast<qint64>(section.baselineSize)));
        m_diffSectionTable->setItem(
            row,
            2,
            new NumberTableItem(formatSize(section.currentSize),
                                static_cast<qint64>(section.currentSize)));
        m_diffSectionTable->setItem(row, 3, deltaItem(section.delta));
        m_diffSectionTable->setItem(row, 4, statusItem(section.status));
    }
}

void FirmwarePane::renderDiffSymbols()
{
    const QString query = m_diffFilterEdit->text().trimmed().toLower();
    auto matches = [&query](const QString &name) {
        return query.isEmpty() || name.toLower().contains(query);
    };
    const int total = static_cast<int>(m_diffSymbols.size());
    int filtered = 0;
    for (const SymbolDelta &symbol : m_diffSymbols) {
        if (matches(symbol.name)) {
            ++filtered;
        }
    }
    const int shown = std::min(filtered, kSymbolRowLimit);

    m_diffSymbolTable->setSortingEnabled(false);
    m_diffSymbolTable->setRowCount(0);
    m_diffSymbolTable->setRowCount(shown);
    int row = 0;
    for (const SymbolDelta &symbol : m_diffSymbols) {
        if (row >= shown) {
            break;
        }
        if (matches(symbol.name)) {
            fillDiffSymbolRow(row, symbol);
            ++row;
        }
    }
    m_diffSymbolTable->setSortingEnabled(true);

    if (!query.isEmpty()) {
        m_diffSymbolCountLabel->setText(
            QStringLiteral("显示 %1 / %2（共 %3 个符号）").arg(shown).arg(filtered).arg(total));
    } else {
        m_diffSymbolCountLabel->setText(QStringLiteral("共 %1 个符号").arg(total));
    }

    if (filtered > kSymbolRowLimit) {
        m_diffSymbolNoteLabel->setText(
            QStringLiteral("结果超过 %1 行，只显示前 %1 行；请用名称过滤缩小范围。")
                .arg(kSymbolRowLimit));
    } else if (total == 0) {
        m_diffSymbolNoteLabel->setText(QStringLiteral("没有可比较的符号。"));
    } else if (!query.isEmpty() && filtered == 0) {
        m_diffSymbolNoteLabel->setText(QStringLiteral("没有名称匹配的符号。"));
    } else {
        m_diffSymbolNoteLabel->clear();
    }
}

void FirmwarePane::fillDiffSymbolRow(int row, const SymbolDelta &symbol)
{
    m_diffSymbolTable->setItem(row, 0, item(symbol.name));
    m_diffSymbolTable->setItem(
        row,
        1,
        new NumberTableItem(formatSize(symbol.baselineSize),
                            symbol.baselineSize ? static_cast<qint64>(*symbol.baselineSize) : -1));
    m_diffSymbolTable->setItem(
        row,
        2,
        new NumberTableItem(formatSize(symbol.currentSize),
                            symbol.currentSize ? static_cast<qint64>(*symbol.currentSize) : -1));
    m_diffSymbolTable->setItem(row, 3, deltaItem(symbol.delta));
    m_diffSymbolTable->setItem(row, 4, statusItem(symbol.status));
}

// ---- empty / error --------------------------------------------------------------------

void FirmwarePane::showEmpty()
{
    m_overviewContent->hide();
    m_overviewEmpty->show();
    m_memoryContent->hide();
    m_memoryEmpty->show();
    m_symbolsContent->hide();
    m_symbolsEmpty->show();
    m_elfSymbols.clear();
    m_mapSymbols.clear();
    m_symbolKind.clear();
    for (QTableWidget *table : {m_topTable, m_memoryTable, m_segmentTable, m_symbolTable}) {
        table->setRowCount(0);
    }
    m_symbolCountLabel->setText(QStringLiteral("共 0 个符号"));
    m_symbolNoteLabel->clear();
    clearDiff();
    m_compareContent->hide();
    m_compareEmpty->show();
}

void FirmwarePane::showError(const QString &message)
{
    m_errorLabel->setText(message);
    m_errorLabel->setToolTip(message);
}

void FirmwarePane::clearError()
{
    m_errorLabel->clear();
    m_errorLabel->setToolTip(QString());
}

} // namespace egt::firmware
