#include "tools/fwmerge/presentation/pane.h"

#include "core/Settings.h"
#include "tools/fwmerge/application/messages.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QComboBox>
#include <QDebug>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>

namespace egt::fwmerge {
namespace {

const QColor kErrorColor(0xcf, 0x22, 0x2e);
const QColor kStatusColor(0x6e, 0x77, 0x81);
const QColor kNoteColor(0x9a, 0x67, 0x00);
const QColor kAddedColor(0x1a, 0x7f, 0x37);
const QColor kRemovedColor(0xcf, 0x22, 0x2e);
const QColor kChangedColor(0x9a, 0x67, 0x00);

QString groupDigits(quint64 value)
{
    QString text = QString::number(value);
    for (int index = text.size() - 3; index > 0; index -= 3) {
        text.insert(index, QLatin1Char(','));
    }
    return text;
}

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

QString slotName(int slot)
{
    return slot == 0 ? QStringLiteral("A") : QStringLiteral("B");
}

QString policyText(MergePolicy policy)
{
    switch (policy) {
    case MergePolicy::KeepRight:
        return QStringLiteral("以右（B）为准");
    case MergePolicy::KeepLeft:
        return QStringLiteral("以左（A）为准");
    case MergePolicy::RejectOnConflict:
        return QStringLiteral("有冲突则拒绝");
    }
    return QStringLiteral("未知策略");
}

QString diffKindText(DiffKind kind)
{
    switch (kind) {
    case DiffKind::Added:
        return QStringLiteral("仅 B（新增）");
    case DiffKind::Removed:
        return QStringLiteral("仅 A（移除）");
    case DiffKind::Changed:
        return QStringLiteral("内容不同");
    }
    return QStringLiteral("未知");
}

QColor diffKindColor(DiffKind kind)
{
    switch (kind) {
    case DiffKind::Added:
        return kAddedColor;
    case DiffKind::Removed:
        return kRemovedColor;
    case DiffKind::Changed:
        return kChangedColor;
    }
    return kChangedColor;
}

/// A table cell for a capped preview; "…" says the run is longer than the
/// bytes shown (an absent side stays "—").
QString previewCell(const QByteArray &preview, quint64 length)
{
    QString text = hexPreview(preview);
    if (!preview.isEmpty() && length > quint64(preview.size())) {
        text += QStringLiteral(" …");
    }
    return text;
}

} // namespace

QString formatAddress(quint32 address)
{
    return QStringLiteral("0x%1").arg(
        QString::number(address, 16).toUpper().rightJustified(8, QLatin1Char('0')));
}

bool parseAddressText(const QString &text, quint32 *address)
{
    if (address == nullptr) {
        return false;
    }
    QString value = text.trimmed();
    if (value.startsWith(QLatin1String("0x")) || value.startsWith(QLatin1String("0X"))) {
        value.remove(0, 2);
    }
    if (value.isEmpty() || value.size() > 8) {
        return false;
    }
    bool ok = false;
    const uint parsed = value.toUInt(&ok, 16);
    if (!ok) {
        return false;
    }
    *address = parsed;
    return true;
}

QString hexPreview(const QByteArray &bytes)
{
    if (bytes.isEmpty()) {
        return QStringLiteral("—");
    }
    QStringList parts;
    const int count = std::min<int>(bytes.size(), kPreviewBytes);
    for (int index = 0; index < count; ++index) {
        parts.append(QStringLiteral("%1")
                         .arg(int(uchar(bytes.at(index))), 2, 16, QLatin1Char('0'))
                         .toUpper());
    }
    QString text = parts.join(QLatin1Char(' '));
    if (bytes.size() > kPreviewBytes) {
        text += QStringLiteral(" …");
    }
    return text;
}

FwmergePane::FwmergePane(IFwmergeApi &api, QWidget *parent)
    : FwmergePane(api, FwmergePickers{}, std::shared_ptr<Settings>{}, parent)
{
}

FwmergePane::FwmergePane(IFwmergeApi &api, FwmergePickers pickers,
                         std::shared_ptr<Settings> settings, QWidget *parent)
    : QWidget(parent)
    , m_api(api)
    , m_pickers(std::move(pickers))
    , m_settings(std::move(settings))
{
    buildUi();
    updateActions();
}

FwmergePane::~FwmergePane() = default;

bool FwmergePane::hasImage(int slot) const
{
    return m_images[slot == 1 ? 1 : 0].has_value();
}

QLineEdit *FwmergePane::pathEdit(int slot) const
{
    return m_slots[slot == 1 ? 1 : 0].pathEdit;
}

QComboBox *FwmergePane::formatCombo(int slot) const
{
    return m_slots[slot == 1 ? 1 : 0].formatCombo;
}

QLineEdit *FwmergePane::baseEdit(int slot) const
{
    return m_slots[slot == 1 ? 1 : 0].baseEdit;
}

QPushButton *FwmergePane::browseButton(int slot) const
{
    return m_slots[slot == 1 ? 1 : 0].browseButton;
}

QPushButton *FwmergePane::loadButton(int slot) const
{
    return m_slots[slot == 1 ? 1 : 0].loadButton;
}

QLabel *FwmergePane::infoLabel(int slot) const
{
    return m_slots[slot == 1 ? 1 : 0].infoLabel;
}

FwmergePane::SlotWidgets &FwmergePane::slotWidgets(int slot)
{
    return m_slots[slot <= 0 ? 0 : 1];
}

ImageFormat FwmergePane::slotFormat(int slot) const
{
    return ImageFormat(m_slots[slot == 1 ? 1 : 0].formatCombo->currentData().toInt());
}

void FwmergePane::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addWidget(buildSlot(0, QStringLiteral("镜像 A")));
    layout->addWidget(buildSlot(1, QStringLiteral("镜像 B")));

    auto *actions = new QGroupBox(QStringLiteral("合并与对比"), this);
    auto *grid = new QGridLayout(actions);
    grid->addWidget(new QLabel(QStringLiteral("冲突处理"), actions), 0, 0);
    m_policyCombo = new QComboBox(actions);
    m_policyCombo->addItem(QStringLiteral("以右（B）为准"), int(MergePolicy::KeepRight));
    m_policyCombo->addItem(QStringLiteral("以左（A）为准"), int(MergePolicy::KeepLeft));
    m_policyCombo->addItem(QStringLiteral("有冲突则拒绝"), int(MergePolicy::RejectOnConflict));
    grid->addWidget(m_policyCombo, 0, 1);
    m_mergeButton = new QPushButton(QStringLiteral("合并"), actions);
    m_compareButton = new QPushButton(QStringLiteral("对比"), actions);
    grid->addWidget(m_mergeButton, 0, 2);
    grid->addWidget(m_compareButton, 0, 3);
    m_statusLabel = new QLabel(actions);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QPalette statusPalette = m_statusLabel->palette();
    statusPalette.setColor(QPalette::WindowText, kStatusColor);
    m_statusLabel->setPalette(statusPalette);
    grid->addWidget(m_statusLabel, 1, 0, 1, 4);
    grid->setColumnStretch(1, 1);
    layout->addWidget(actions);

    m_errorLabel = new QLabel(this);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QPalette errorPalette = m_errorLabel->palette();
    errorPalette.setColor(QPalette::WindowText, kErrorColor);
    m_errorLabel->setPalette(errorPalette);
    layout->addWidget(m_errorLabel);

    m_tabs = new QTabWidget(this);
    buildMergeTab();
    buildDiffTab();
    layout->addWidget(m_tabs, 1);

    auto *exportBox = new QGroupBox(QStringLiteral("导出合并镜像"), this);
    auto *exportRow = new QHBoxLayout(exportBox);
    exportRow->addWidget(new QLabel(QStringLiteral("起始地址"), exportBox));
    m_exportBaseEdit = new QLineEdit(QStringLiteral("0x00000000"), exportBox);
    m_exportBaseEdit->setMaximumWidth(130);
    exportRow->addWidget(m_exportBaseEdit);
    exportRow->addWidget(new QLabel(QStringLiteral("空洞填充"), exportBox));
    m_gapCombo = new QComboBox(exportBox);
    m_gapCombo->addItem(QStringLiteral("填充 0x00"), int(BinGapPolicy::FillZero));
    m_gapCombo->addItem(QStringLiteral("填充 0xFF"), int(BinGapPolicy::FillErase));
    m_gapCombo->addItem(QStringLiteral("不填充（有空洞则报错）"), int(BinGapPolicy::Reject));
    exportRow->addWidget(m_gapCombo);
    exportRow->addStretch(1);
    m_exportHexButton = new QPushButton(QStringLiteral("导出 HEX…"), exportBox);
    m_exportBinButton = new QPushButton(QStringLiteral("导出 BIN…"), exportBox);
    exportRow->addWidget(m_exportHexButton);
    exportRow->addWidget(m_exportBinButton);
    layout->addWidget(exportBox);

    connect(m_mergeButton, &QPushButton::clicked, this, [this]() {
        try {
            onMerge();
        } catch (const std::exception &exception) {
            showStatus(QString());
            showError(QString::fromUtf8(exception.what()));
        } catch (...) {
            showStatus(QString());
            showError(QStringLiteral("合并失败"));
        }
    });
    connect(m_compareButton, &QPushButton::clicked, this, [this]() {
        try {
            onCompare();
        } catch (const std::exception &exception) {
            showStatus(QString());
            showError(QString::fromUtf8(exception.what()));
        } catch (...) {
            showStatus(QString());
            showError(QStringLiteral("对比失败"));
        }
    });
    connect(m_exportHexButton, &QPushButton::clicked, this, [this]() {
        try {
            exportAs(ImageFormat::IntelHex);
        } catch (const std::exception &exception) {
            showStatus(QString());
            showError(QString::fromUtf8(exception.what()));
        } catch (...) {
            showStatus(QString());
            showError(QStringLiteral("导出失败"));
        }
    });
    connect(m_exportBinButton, &QPushButton::clicked, this, [this]() {
        try {
            exportAs(ImageFormat::Binary);
        } catch (const std::exception &exception) {
            showStatus(QString());
            showError(QString::fromUtf8(exception.what()));
        } catch (...) {
            showStatus(QString());
            showError(QStringLiteral("导出失败"));
        }
    });
}

QWidget *FwmergePane::buildSlot(int slot, const QString &title)
{
    auto *box = new QGroupBox(title, this);
    auto *grid = new QGridLayout(box);
    SlotWidgets &widgets = m_slots[slot];

    widgets.pathEdit = new QLineEdit(box);
    widgets.pathEdit->setPlaceholderText(QStringLiteral("选择或输入 .hex / .bin 文件"));
    widgets.browseButton = new QPushButton(QStringLiteral("浏览…"), box);
    grid->addWidget(new QLabel(QStringLiteral("文件"), box), 0, 0);
    grid->addWidget(widgets.pathEdit, 0, 1, 1, 4);
    grid->addWidget(widgets.browseButton, 0, 5);

    widgets.formatCombo = new QComboBox(box);
    widgets.formatCombo->addItem(QStringLiteral("自动识别"), int(ImageFormat::Auto));
    widgets.formatCombo->addItem(QStringLiteral("Intel HEX"), int(ImageFormat::IntelHex));
    widgets.formatCombo->addItem(QStringLiteral("BIN"), int(ImageFormat::Binary));
    widgets.baseEdit = new QLineEdit(QStringLiteral("0x00000000"), box);
    widgets.baseEdit->setMaximumWidth(130);
    widgets.baseEdit->setToolTip(QStringLiteral("仅 BIN（或自动识别为 BIN）时使用"));
    widgets.loadButton = new QPushButton(QStringLiteral("加载"), box);
    grid->addWidget(new QLabel(QStringLiteral("格式"), box), 1, 0);
    grid->addWidget(widgets.formatCombo, 1, 1);
    grid->addWidget(new QLabel(QStringLiteral("起始地址（BIN）"), box), 1, 2);
    grid->addWidget(widgets.baseEdit, 1, 3);
    grid->addWidget(widgets.loadButton, 1, 5);

    widgets.infoLabel = new QLabel(QStringLiteral("尚未加载"), box);
    widgets.infoLabel->setWordWrap(true);
    widgets.infoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    grid->addWidget(widgets.infoLabel, 2, 0, 1, 6);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(4, 1);

    connect(widgets.browseButton, &QPushButton::clicked, this, [this, slot]() {
        try {
            onBrowse(slot);
        } catch (const std::exception &exception) {
            showError(QString::fromUtf8(exception.what()));
        } catch (...) {
            showError(QStringLiteral("打开镜像失败"));
        }
    });
    connect(widgets.loadButton, &QPushButton::clicked, this, [this, slot]() {
        try {
            onLoad(slot);
        } catch (const std::exception &exception) {
            showError(QString::fromUtf8(exception.what()));
        } catch (...) {
            showError(QStringLiteral("加载镜像失败"));
        }
    });
    connect(widgets.formatCombo, &QComboBox::currentIndexChanged, this,
            [this, slot](int) { onFormatChanged(slot); });

    onFormatChanged(slot);
    return box;
}

void FwmergePane::buildMergeTab()
{
    auto *page = new QWidget(m_tabs);
    auto *layout = new QVBoxLayout(page);
    m_mergeSummary = new QLabel(QStringLiteral("尚未合并。"), page);
    m_mergeSummary->setWordWrap(true);
    m_mergeSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_mergeNote = new QLabel(page);
    m_mergeNote->setWordWrap(true);
    QPalette notePalette = m_mergeNote->palette();
    notePalette.setColor(QPalette::WindowText, kNoteColor);
    m_mergeNote->setPalette(notePalette);
    m_conflictTable = makeTable({QStringLiteral("起始地址"), QStringLiteral("长度"),
                                 QStringLiteral("A 预览"), QStringLiteral("B 预览")});
    layout->addWidget(m_mergeSummary);
    layout->addWidget(m_mergeNote);
    layout->addWidget(m_conflictTable, 1);
    m_tabs->addTab(page, QStringLiteral("合并结果"));
}

void FwmergePane::buildDiffTab()
{
    auto *page = new QWidget(m_tabs);
    auto *layout = new QVBoxLayout(page);
    m_diffSummary = new QLabel(QStringLiteral("尚未对比。"), page);
    m_diffSummary->setWordWrap(true);
    m_diffSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_diffNote = new QLabel(page);
    m_diffNote->setWordWrap(true);
    QPalette notePalette = m_diffNote->palette();
    notePalette.setColor(QPalette::WindowText, kNoteColor);
    m_diffNote->setPalette(notePalette);
    m_diffTable = makeTable({QStringLiteral("类型"), QStringLiteral("起始地址"),
                             QStringLiteral("长度"), QStringLiteral("A 预览"),
                             QStringLiteral("B 预览")});
    layout->addWidget(m_diffSummary);
    layout->addWidget(m_diffNote);
    layout->addWidget(m_diffTable, 1);
    m_tabs->addTab(page, QStringLiteral("差异对比"));
}

void FwmergePane::onFormatChanged(int slot)
{
    const bool usesBase = slotFormat(slot) != ImageFormat::IntelHex;
    slotWidgets(slot).baseEdit->setEnabled(usesBase);
}

void FwmergePane::onBrowse(int slot)
{
    const QString caption = QStringLiteral("选择镜像 %1").arg(slotName(slot));
    const QString filter =
        QStringLiteral("镜像文件 (*.hex *.bin *.img);;Intel HEX (*.hex);;BIN (*.bin *.img);;所有文件 (*)");
    const QString dir = lastDir(QStringLiteral("fwmerge/lastDir"));
    QString path;
    if (m_pickers.open) {
        path = m_pickers.open(this, caption, filter, dir);
    } else {
        path = QFileDialog::getOpenFileName(this, caption, dir, filter);
    }
    if (path.isEmpty()) {
        return;
    }
    slotWidgets(slot).pathEdit->setText(path);
    rememberDir(QStringLiteral("fwmerge/lastDir"), path);
    loadSlot(slot, path);
}

void FwmergePane::onLoad(int slot)
{
    const QString path = slotWidgets(slot).pathEdit->text().trimmed();
    if (path.isEmpty()) {
        showError(messages::pathRequired());
        return;
    }
    loadSlot(slot, path);
}

void FwmergePane::loadSlot(int slot, const QString &path)
{
    clearError();
    const ImageFormat format = slotFormat(slot);
    quint32 base = 0;
    if (format != ImageFormat::IntelHex
        && !parseAddressText(slotWidgets(slot).baseEdit->text(), &base)) {
        showError(QStringLiteral("起始地址无效：请填写 0x00000000 到 0xFFFFFFFF 之间的十六进制地址"));
        return;
    }

    showStatus(QStringLiteral("正在加载镜像 %1…").arg(slotName(slot)));
    try {
        ImageLoadRequest request;
        request.path = path;
        request.format = format;
        request.baseAddress = base;
        LoadedImage loaded;
        QString error;
        if (!m_api.load(request, &loaded, &error)) {
            showStatus(QString());
            showError(error.isEmpty() ? QStringLiteral("加载镜像失败") : error);
            return;
        }
        applyLoaded(slot, loaded);
    } catch (const std::exception &exception) {
        showStatus(QString());
        const QString detail = QString::fromUtf8(exception.what());
        showError(detail.isEmpty() ? QStringLiteral("加载镜像失败") : detail);
    } catch (...) {
        showStatus(QString());
        showError(QStringLiteral("加载镜像失败"));
    }
}

void FwmergePane::applyLoaded(int slot, const LoadedImage &loaded)
{
    m_images[slot].emplace(loaded.image);
    m_infos[slot] = loaded.info;
    invalidateResults();

    const ImageInfo &info = m_infos[slot];
    QString text = QStringLiteral("%1 · %2 字节 · %3 段")
                       .arg(imageFormatName(info.format))
                       .arg(groupDigits(info.byteCount))
                       .arg(info.chunkCount);
    if (info.firstAddress && info.lastAddress) {
        text += QStringLiteral(" · %1 – %2")
                    .arg(formatAddress(*info.firstAddress), formatAddress(*info.lastAddress));
    } else {
        text += QStringLiteral(" · 空镜像");
    }
    if (info.format == ImageFormat::IntelHex) {
        text += QStringLiteral(" · %1 条记录").arg(groupDigits(quint64(info.recordCount)));
    }
    slotWidgets(slot).infoLabel->setText(text);
    showStatus(QStringLiteral("已加载镜像 %1").arg(slotName(slot)));
    updateActions();
}

void FwmergePane::onMerge()
{
    clearError();
    if (!m_images[0] || !m_images[1]) {
        showError(QStringLiteral("请先加载两个镜像"));
        return;
    }
    const MergePolicy policy = MergePolicy(m_policyCombo->currentData().toInt());
    showStatus(QStringLiteral("正在合并…"));
    MergeResult result;
    QString error;
    try {
        if (!m_api.merge(*m_images[0], *m_images[1], policy, &result, &error)) {
            showStatus(QString());
            invalidateResults();
            updateActions();
            showError(error.isEmpty() ? QStringLiteral("合并失败") : error);
            return;
        }
    } catch (const std::exception &exception) {
        showStatus(QString());
        invalidateResults();
        updateActions();
        const QString detail = QString::fromUtf8(exception.what());
        showError(detail.isEmpty() ? QStringLiteral("合并失败") : detail);
        return;
    }
    applyMerge(result);
}

void FwmergePane::applyMerge(const MergeResult &result)
{
    m_merged = result.merged;
    m_mergeResult = result;

    const MergeStats &stats = result.stats;
    const MergePolicy policy = MergePolicy(m_policyCombo->currentData().toInt());
    m_mergeSummary->setText(
        QStringLiteral("合并完成：重叠 %1 字节（相同 %2，冲突 %3）· 仅 A %4 · 仅 B %5 · "
                       "合并后 %6 字节 · 冲突段 %7 · 策略：%8")
            .arg(groupDigits(stats.overlapBytes))
            .arg(groupDigits(stats.identicalBytes))
            .arg(groupDigits(stats.conflictBytes))
            .arg(groupDigits(stats.leftOnlyBytes))
            .arg(groupDigits(stats.rightOnlyBytes))
            .arg(groupDigits(stats.mergedBytes))
            .arg(groupDigits(stats.conflictRangeCount))
            .arg(policyText(policy)));

    if (stats.conflictsTruncated) {
        m_mergeNote->setText(
            QStringLiteral("冲突段过多：仅显示前 %1 段（共 %2 段），统计数字仍是完整值。")
                .arg(kConflictRowLimit)
                .arg(groupDigits(stats.conflictRangeCount)));
    } else if (!result.hasConflicts()) {
        m_mergeNote->setText(QStringLiteral("没有冲突：重叠地址上的字节完全一致。"));
    } else {
        m_mergeNote->setText(
            QStringLiteral("发现 %1 段冲突（%2 字节），导出按“%3”处理。")
                .arg(groupDigits(stats.conflictRangeCount))
                .arg(groupDigits(stats.conflictBytes))
                .arg(policyText(policy)));
    }
    fillConflictTable(result);
    if (result.merged.firstAddress()) {
        m_exportBaseEdit->setText(formatAddress(*result.merged.firstAddress()));
    }
    showStatus(QStringLiteral("合并完成"));
    updateActions();
}

void FwmergePane::onCompare()
{
    clearError();
    if (!m_images[0] || !m_images[1]) {
        showError(QStringLiteral("请先加载两个镜像"));
        return;
    }
    showStatus(QStringLiteral("正在对比…"));
    ImageComparison comparison;
    QString error;
    try {
        if (!m_api.compare(*m_images[0], *m_images[1], &comparison, &error)) {
            showStatus(QString());
            m_comparison.reset();
            m_diffSummary->setText(QStringLiteral("对比失败。"));
            m_diffNote->clear();
            m_diffTable->setRowCount(0);
            showError(error.isEmpty() ? QStringLiteral("对比失败") : error);
            return;
        }
    } catch (const std::exception &exception) {
        showStatus(QString());
        m_comparison.reset();
        m_diffSummary->setText(QStringLiteral("对比失败。"));
        m_diffNote->clear();
        m_diffTable->setRowCount(0);
        const QString detail = QString::fromUtf8(exception.what());
        showError(detail.isEmpty() ? QStringLiteral("对比失败") : detail);
        return;
    }
    applyComparison(comparison);
}

void FwmergePane::applyComparison(const ImageComparison &comparison)
{
    m_comparison = comparison;
    const CompareStats &stats = comparison.stats;
    m_diffSummary->setText(
        QStringLiteral("相同 %1 字节 · 仅 A %2 字节 · 仅 B %3 字节 · 变更 %4 字节 · "
                       "差异段 %5（A 共 %6 字节，B 共 %7 字节）")
            .arg(groupDigits(stats.sameBytes))
            .arg(groupDigits(stats.removedBytes))
            .arg(groupDigits(stats.addedBytes))
            .arg(groupDigits(stats.changedBytes))
            .arg(groupDigits(stats.rangeCount))
            .arg(groupDigits(stats.leftBytes))
            .arg(groupDigits(stats.rightBytes)));

    if (stats.rangesTruncated) {
        m_diffNote->setText(
            QStringLiteral("差异段过多：仅显示前 %1 段（共 %2 段），统计数字仍是完整值。")
                .arg(kDiffRowLimit)
                .arg(groupDigits(stats.rangeCount)));
    } else if (stats.rangeCount == 0) {
        m_diffNote->setText(QStringLiteral("两个镜像完全一致。"));
    } else {
        m_diffNote->setText(QStringLiteral("共 %1 段差异（新增 %2，移除 %3，变更 %4）。")
                                .arg(groupDigits(stats.rangeCount))
                                .arg(groupDigits(stats.addedBytes))
                                .arg(groupDigits(stats.removedBytes))
                                .arg(groupDigits(stats.changedBytes)));
    }
    fillDiffTable(comparison);
    showStatus(QStringLiteral("对比完成"));
}

void FwmergePane::invalidateResults()
{
    m_merged.reset();
    m_mergeResult.reset();
    m_comparison.reset();

    m_mergeSummary->setText(QStringLiteral("尚未合并。"));
    m_mergeNote->clear();
    m_conflictTable->setRowCount(0);
    m_diffSummary->setText(QStringLiteral("尚未对比。"));
    m_diffNote->clear();
    m_diffTable->setRowCount(0);
    m_exportHexButton->setEnabled(false);
    m_exportBinButton->setEnabled(false);
}

void FwmergePane::fillConflictTable(const MergeResult &result)
{
    const int rows = std::min<int>(result.conflicts.size(), kConflictRowLimit);
    m_conflictTable->setUpdatesEnabled(false);
    m_conflictTable->clearContents();
    m_conflictTable->setRowCount(rows);
    for (int row = 0; row < rows; ++row) {
        const ConflictRange &conflict = result.conflicts.at(row);
        m_conflictTable->setItem(row, 0, item(formatAddress(conflict.address)));
        m_conflictTable->setItem(row, 1, item(groupDigits(conflict.length)));
        m_conflictTable->setItem(row, 2, item(previewCell(conflict.leftPreview, conflict.length)));
        m_conflictTable->setItem(row, 3,
                                 item(previewCell(conflict.rightPreview, conflict.length)));
    }
    m_conflictTable->setUpdatesEnabled(true);
}

void FwmergePane::fillDiffTable(const ImageComparison &comparison)
{
    const int rows = std::min<int>(comparison.ranges.size(), kDiffRowLimit);
    m_diffTable->setUpdatesEnabled(false);
    m_diffTable->clearContents();
    m_diffTable->setRowCount(rows);
    for (int row = 0; row < rows; ++row) {
        const DiffRange &range = comparison.ranges.at(row);
        auto *kind = item(diffKindText(range.kind));
        kind->setForeground(QBrush(diffKindColor(range.kind)));
        m_diffTable->setItem(row, 0, kind);
        m_diffTable->setItem(row, 1, item(formatAddress(range.address)));
        m_diffTable->setItem(row, 2, item(groupDigits(range.length)));
        m_diffTable->setItem(row, 3, item(previewCell(range.leftPreview, range.length)));
        m_diffTable->setItem(row, 4, item(previewCell(range.rightPreview, range.length)));
    }
    m_diffTable->setUpdatesEnabled(true);
}

void FwmergePane::updateActions()
{
    const bool both = m_images[0].has_value() && m_images[1].has_value();
    m_mergeButton->setEnabled(both);
    m_compareButton->setEnabled(both);
    m_exportHexButton->setEnabled(m_merged.has_value());
    m_exportBinButton->setEnabled(m_merged.has_value());
}

void FwmergePane::exportAs(ImageFormat format)
{
    clearError();
    if (!m_merged) {
        showError(QStringLiteral("请先合并两个镜像"));
        return;
    }
    const bool hexadecimal = format == ImageFormat::IntelHex;
    const QString caption = hexadecimal ? QStringLiteral("导出合并镜像（HEX）")
                                        : QStringLiteral("导出合并镜像（BIN）");
    const QString suggested = hexadecimal ? QStringLiteral("merged.hex")
                                          : QStringLiteral("merged.bin");
    const QString filter = hexadecimal
        ? QStringLiteral("Intel HEX (*.hex);;所有文件 (*)")
        : QStringLiteral("BIN (*.bin *.img);;所有文件 (*)");
    const QString dir = lastDir(QStringLiteral("fwmerge/lastExportDir"));
    QString path;
    if (m_pickers.save) {
        path = m_pickers.save(this, caption, suggested, filter, dir);
    } else {
        const QString initial = dir.isEmpty() ? suggested : QDir(dir).filePath(suggested);
        path = QFileDialog::getSaveFileName(this, caption, initial, filter);
    }
    if (path.isEmpty()) {
        return;
    }
    rememberDir(QStringLiteral("fwmerge/lastExportDir"), path);

    ExportRequest request;
    request.path = path;
    request.format = format;
    if (!hexadecimal) {
        quint32 base = 0;
        if (!parseAddressText(m_exportBaseEdit->text(), &base)) {
            showError(QStringLiteral("导出起始地址无效"));
            return;
        }
        request.binary.baseAddress = base;
        request.binary.gapPolicy = BinGapPolicy(m_gapCombo->currentData().toInt());
    }

    showStatus(QStringLiteral("正在导出…"));
    try {
        ExportResult result;
        QString error;
        if (!m_api.exportImage(*m_merged, request, &result, &error)) {
            showStatus(QString());
            showError(error.isEmpty() ? QStringLiteral("导出失败") : error);
            return;
        }
        showStatus(QStringLiteral("已导出 %1（%2 字节）")
                       .arg(result.path)
                       .arg(groupDigits(quint64(result.bytesWritten))));
    } catch (const std::exception &exception) {
        showStatus(QString());
        const QString detail = QString::fromUtf8(exception.what());
        showError(detail.isEmpty() ? QStringLiteral("导出失败") : detail);
    } catch (...) {
        showStatus(QString());
        showError(QStringLiteral("导出失败"));
    }
}

void FwmergePane::showError(const QString &message)
{
    m_errorLabel->setText(message);
    m_errorLabel->setToolTip(message);
}

void FwmergePane::clearError()
{
    m_errorLabel->clear();
    m_errorLabel->setToolTip(QString());
}

void FwmergePane::showStatus(const QString &message)
{
    m_statusLabel->setText(message);
    m_statusLabel->setToolTip(message);
}

QString FwmergePane::lastDir(const QString &key) const
{
    if (!m_settings) {
        return QString();
    }
    try {
        return m_settings->stringValue(key);
    } catch (...) {
        return QString();
    }
}

void FwmergePane::rememberDir(const QString &key, const QString &path)
{
    if (!m_settings) {
        return;
    }
    try {
        const QString dir = QFileInfo(path).absolutePath();
        if (!dir.isEmpty()) {
            m_settings->setValue(key, dir);
        }
    } catch (...) {
        qWarning() << "fwmerge pane: saving the last directory failed";
    }
}

} // namespace egt::fwmerge
