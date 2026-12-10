#include "tools/hci/presentation/HciPane.h"

#include "tools/hci/application/HciTypes.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDebug>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace egt::hci {
namespace {

const QString kErrorColor = QStringLiteral("#cf222e");
const QString kNoticeColor = QStringLiteral("#9a6700");

const QStringList kColumns = {QStringLiteral("序号"), QStringLiteral("时间"),
                              QStringLiteral("方向"), QStringLiteral("类型"),
                              QStringLiteral("长度"), QStringLiteral("摘要")};

const QString kHint =
    QStringLiteral("打开 Android btsnoop 日志（btsnoop_hci.log）查看 HCI 命令与事件");

QString kindLabel(const QString &kind)
{
    if (kind == QLatin1String("command")) {
        return QStringLiteral("命令");
    }
    if (kind == QLatin1String("event")) {
        return QStringLiteral("事件");
    }
    if (kind == QLatin1String("acl")) {
        return QStringLiteral("ACL");
    }
    if (kind == QLatin1String("sco")) {
        return QStringLiteral("SCO");
    }
    if (kind == QLatin1String("iso")) {
        return QStringLiteral("ISO");
    }
    if (kind == QLatin1String("unknown")) {
        return QStringLiteral("未知");
    }
    return kind;
}

QString directionLabel(const QString &direction)
{
    if (direction == QLatin1String("sent")) {
        return QStringLiteral("发送");
    }
    if (direction == QLatin1String("received")) {
        return QStringLiteral("接收");
    }
    return direction;
}

QString directionDetail(const QString &direction)
{
    if (direction == QLatin1String("sent")) {
        return QStringLiteral("发送（主机 → 控制器）");
    }
    if (direction == QLatin1String("received")) {
        return QStringLiteral("接收（控制器 → 主机）");
    }
    return direction;
}

/// English thousands separators, as the Python f"{value:,}" formats them.
QString grouped(qint64 value)
{
    const bool negative = value < 0;
    QString digits = QString::number(negative ? -value : value);
    for (qsizetype index = digits.size() - 3; index > 0; index -= 3) {
        digits.insert(index, QLatin1Char(','));
    }
    return negative ? QString(QLatin1Char('-')) + digits : digits;
}

QString defaultFilePicker(QWidget *parent)
{
    return QFileDialog::getOpenFileName(parent, QStringLiteral("打开 btsnoop 日志"),
                                        QString(),
                                        QStringLiteral("btsnoop 日志 (*.log *.btsnoop *.cfa);;"
                                                       "所有文件 (*)"));
}

} // namespace

QString formatTimeUs(qint64 unixUs)
{
    return QDateTime::fromMSecsSinceEpoch(unixUs / 1000)
        .toString(QStringLiteral("MM-dd HH:mm:ss.zzz"));
}

QString formatDatetimeUs(qint64 unixUs)
{
    return QDateTime::fromMSecsSinceEpoch(unixUs / 1000)
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

QString formatHexBlock(const QString &text, int perLine)
{
    const QStringList tokens = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        return QStringLiteral("（空）");
    }
    const int width = std::max(perLine, 1);
    QStringList lines;
    for (qsizetype start = 0; start < tokens.size(); start += width) {
        lines.append(tokens.mid(start, width).join(QLatin1Char(' ')));
    }
    return lines.join(QLatin1Char('\n'));
}

QString describeDetail(const HciDetail &detail)
{
    const HciRow &row = detail.row;
    QStringList lines;
    lines.append(QStringLiteral("序号: %1").arg(row.index));
    lines.append(QStringLiteral("时间: %1（Unix 微秒 %2）")
                     .arg(formatDatetimeUs(row.unixTimestampUs))
                     .arg(row.unixTimestampUs));
    lines.append(QStringLiteral("方向: %1").arg(directionDetail(row.direction)));
    lines.append(QStringLiteral("类型: %1").arg(kindLabel(row.kind)));
    lines.append(QStringLiteral("长度: %1 字节").arg(row.length));
    lines.append(QStringLiteral("摘要: %1").arg(row.summary));
    lines.append(QString());
    for (const auto &field : detail.fields) {
        lines.append(QStringLiteral("%1: %2").arg(field.first, field.second));
    }
    lines.append(QString());
    lines.append(QStringLiteral("原始 hex:"));
    lines.append(formatHexBlock(detail.hex));
    return lines.join(QLatin1Char('\n'));
}

HciPane::HciPane(HciApi *api, QWidget *parent, int maxRows, HciFilePicker filePicker)
    : QWidget(parent), m_api(api), m_maxRows(std::max(maxRows, 1)),
      m_filePicker(std::move(filePicker))
{
    buildUi();
}

void HciPane::buildUi()
{
    m_openButton = new QPushButton(QStringLiteral("打开日志…"), this);
    m_sourceLabel = new QLabel(QStringLiteral("未打开日志"), this);
    m_sourceLabel->setMinimumWidth(120);

    auto *row0 = new QHBoxLayout();
    row0->addWidget(m_openButton);
    row0->addWidget(new QLabel(QStringLiteral("来源"), this));
    row0->addWidget(m_sourceLabel, 1);

    m_formatLabel = new QLabel(QString(), this);
    m_formatLabel->setToolTip(QStringLiteral("btsnoop 文件头：版本、链路类型、文件头时间"));
    m_statsLabel = new QLabel(
        QStringLiteral("记录 0 · 命令 0 · 事件 0 · ACL 0 · SCO 0 · ISO 0 · 未知 0 · 丢包 0"),
        this);
    m_timeLabel = new QLabel(QString(), this);
    auto *row1 = new QHBoxLayout();
    row1->addWidget(m_formatLabel, 1);
    row1->addWidget(m_timeLabel);

    // -- filter bar -----------------------------------------------------------
    auto *filterRow = new QHBoxLayout();
    filterRow->addWidget(new QLabel(QStringLiteral("类型"), this));
    const QVector<QPair<QString, QString>> choices = {
        {QStringLiteral("command"), QStringLiteral("命令")},
        {QStringLiteral("event"), QStringLiteral("事件")},
        {QStringLiteral("acl"), QStringLiteral("ACL")},
        {QStringLiteral("sco"), QStringLiteral("SCO")},
        {QStringLiteral("iso"), QStringLiteral("ISO")},
        {QStringLiteral("unknown"), QStringLiteral("未知")},
    };
    for (const auto &choice : choices) {
        auto *box = new QCheckBox(choice.second, this);
        box->setChecked(true);
        connect(box, &QCheckBox::toggled, this, [this](bool) { onFilterChanged(); });
        m_kindBoxes.insert(choice.first, box);
        filterRow->addWidget(box);
    }
    m_directionCombo = new QComboBox(this);
    m_directionCombo->addItem(QStringLiteral("全部方向"), QVariant());
    m_directionCombo->addItem(QStringLiteral("发送（主机 → 控制器）"), QStringLiteral("sent"));
    m_directionCombo->addItem(QStringLiteral("接收（控制器 → 主机）"), QStringLiteral("received"));
    connect(m_directionCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { onFilterChanged(); });
    filterRow->addWidget(new QLabel(QStringLiteral("方向"), this));
    filterRow->addWidget(m_directionCombo);
    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setPlaceholderText(QStringLiteral("筛选：摘要 / 地址 / opcode"));
    m_searchEdit->setClearButtonEnabled(true);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &HciPane::onSearchChanged);
    filterRow->addWidget(m_searchEdit, 1);
    m_clearFilterButton = new QPushButton(QStringLiteral("清空筛选"), this);
    filterRow->addWidget(m_clearFilterButton);

    // -- table -----------------------------------------------------------------
    m_table = new QTableWidget(0, kColumns.size(), this);
    m_table->setHorizontalHeaderLabels(kColumns);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setAlternatingRowColors(true);
    m_table->setSortingEnabled(false);
    QHeaderView *header = m_table->horizontalHeader();
    for (int column = 0; column < kColumns.size() - 1; ++column) {
        header->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    }
    header->setSectionResizeMode(kColumns.size() - 1, QHeaderView::Stretch);

    // -- detail ----------------------------------------------------------------
    m_detailView = new QPlainTextEdit(this);
    m_detailView->setReadOnly(true);
    m_detailView->setPlaceholderText(QStringLiteral("选择一行查看字段与原始 hex"));
    m_detailView->setMinimumHeight(80);

    m_messageLabel = new QLabel(QString(), this);
    m_messageLabel->setWordWrap(false);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(m_table);
    splitter->addWidget(m_detailView);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row0);
    layout->addLayout(row1);
    layout->addWidget(m_statsLabel);
    layout->addLayout(filterRow);
    layout->addWidget(m_messageLabel);
    layout->addWidget(splitter, 1);

    m_searchTimer = new QTimer(this);
    m_searchTimer->setSingleShot(true);
    m_searchTimer->setInterval(250);
    connect(m_searchTimer, &QTimer::timeout, this, &HciPane::onSearchTimeout);

    connect(m_openButton, &QPushButton::clicked, this, &HciPane::onOpenClicked);
    connect(m_clearFilterButton, &QPushButton::clicked, this, &HciPane::onClearFilterClicked);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &HciPane::onSelectionChanged);

    showMessage(kHint, kNoticeColor);
}

void HciPane::applySnapshot(const HciSnapshotPtr &snapshot)
{
    m_snapshot = snapshot;
    if (snapshot == nullptr) {
        return;
    }
    syncSource(*snapshot);
    syncStats(*snapshot);
    syncTable(*snapshot);
    syncMessage(*snapshot);
}

void HciPane::applyProgress(const HciSnapshotPtr &snapshot)
{
    m_snapshot = snapshot;
    if (snapshot == nullptr) {
        return;
    }
    syncSource(*snapshot);
    syncStats(*snapshot);
    syncMessage(*snapshot);
}

void HciPane::showOverflow(int dropped)
{
    showMessage(QStringLiteral("显示更新过快，已丢弃 %1 条刷新（日志解析不受影响）").arg(dropped),
                kNoticeColor);
}

void HciPane::syncSource(const HciSnapshot &snapshot)
{
    if (!snapshot.path.isEmpty()) {
        m_sourceLabel->setText(QFileInfo(snapshot.path).fileName());
        m_sourceLabel->setToolTip(snapshot.path);
    } else {
        m_sourceLabel->setText(QStringLiteral("未打开日志"));
        m_sourceLabel->setToolTip(QString());
    }
    if (!snapshot.header.has_value() || snapshot.path.isEmpty()) {
        m_formatLabel->setText(QString());
        m_formatLabel->setToolTip(QString());
        return;
    }
    const BtsnoopHeader &header = *snapshot.header;
    QString text = QStringLiteral("btsnoop v%1 · 链路 %2").arg(header.version).arg(header.datalinkText());
    if (header.isoTimestampUnixUs().has_value()) {
        text += QStringLiteral(" · 文件头时间 %1").arg(formatDatetimeUs(*header.isoTimestampUnixUs()));
    }
    m_formatLabel->setText(text);
    m_formatLabel->setToolTip(text);
}

void HciPane::syncStats(const HciSnapshot &snapshot)
{
    m_statsLabel->setText(
        QStringLiteral("记录 %1 · 命令 %2 · 事件 %3 · ACL %4 · SCO %5 · ISO %6 · 未知 %7 · 丢包 %8")
            .arg(grouped(snapshot.total), grouped(snapshot.commands), grouped(snapshot.events),
                 grouped(snapshot.acl), grouped(snapshot.sco), grouped(snapshot.iso),
                 grouped(snapshot.unknown), grouped(snapshot.drops)));
    if (!snapshot.firstTimestampUs.has_value() || !snapshot.lastTimestampUs.has_value()) {
        m_timeLabel->setText(QString());
        return;
    }
    m_timeLabel->setText(QStringLiteral("时间 %1 – %2")
                             .arg(formatTimeUs(*snapshot.firstTimestampUs),
                                  formatTimeUs(*snapshot.lastTimestampUs)));
}

void HciPane::syncTable(const HciSnapshot &snapshot)
{
    const QVector<HciRow> rows = snapshot.rows.mid(0, m_maxRows);
    if (rows == m_shownRows) {
        return;
    }
    m_shownRows = rows;
    m_updatingTable = true;
    m_table->setUpdatesEnabled(false);
    m_table->blockSignals(true);
    m_table->clearContents();
    m_table->setRowCount(rows.size());
    for (qsizetype line = 0; line < rows.size(); ++line) {
        const HciRow &row = rows.at(line);
        const QString values[] = {
            QString::number(row.index),
            formatTimeUs(row.unixTimestampUs),
            directionLabel(row.direction),
            kindLabel(row.kind),
            QString::number(row.length),
            row.summary,
        };
        for (int column = 0; column < kColumns.size(); ++column) {
            auto *item = new QTableWidgetItem(values[column]);
            if (column == 0 || column == 4) {
                item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            }
            if (column == 5) {
                item->setToolTip(values[column]);
            }
            m_table->setItem(line, column, item);
        }
    }
    m_table->blockSignals(false);
    m_table->setUpdatesEnabled(true);
    m_updatingTable = false;
}

void HciPane::syncMessage(const HciSnapshot &snapshot)
{
    if (snapshot.state == HciState::Error) {
        showMessage(snapshot.error.isEmpty() ? QStringLiteral("读取日志失败") : snapshot.error,
                    kErrorColor);
        return;
    }
    if (snapshot.querying) {
        showMessage(QStringLiteral("正在筛选…"), kNoticeColor);
        return;
    }
    if (snapshot.state == HciState::Loading) {
        showMessage(QStringLiteral("正在读取日志… 已解析 %1 条（%2 字节）")
                        .arg(grouped(snapshot.progressRecords))
                        .arg(grouped(snapshot.progressBytes)),
                    kNoticeColor);
        return;
    }
    if (snapshot.state == HciState::Idle && snapshot.path.isEmpty()) {
        showMessage(kHint, kNoticeColor);
        return;
    }
    QStringList notices;
    if (snapshot.truncated) {
        notices.append(QStringLiteral("日志在读取中被截断：%1")
                           .arg(snapshot.error.isEmpty() ? QStringLiteral("记录不完整")
                                                         : snapshot.error));
    }
    const bool rowsTruncated = snapshot.rowsTruncated || snapshot.rows.size() > m_maxRows;
    if (rowsTruncated) {
        const int shown = int(std::min<qsizetype>(snapshot.rows.size(), m_maxRows));
        if (snapshot.filter.isEmpty()) {
            notices.append(QStringLiteral("共 %1 条记录，只显示前 %2 行（已截断）")
                               .arg(grouped(snapshot.matches))
                               .arg(grouped(shown)));
        } else {
            notices.append(QStringLiteral("共 %1 条匹配，只显示前 %2 行（已截断）")
                               .arg(grouped(snapshot.matches))
                               .arg(grouped(shown)));
        }
    }
    if (!notices.isEmpty()) {
        showMessage(notices.join(QStringLiteral("；")), kNoticeColor);
        return;
    }
    if (snapshot.state == HciState::Ready && snapshot.total == 0) {
        showMessage(QStringLiteral("日志里没有记录"), kNoticeColor);
        return;
    }
    if (snapshot.state == HciState::Ready && !snapshot.filter.isEmpty()
        && snapshot.matches == 0) {
        showMessage(QStringLiteral("没有匹配的记录"), kNoticeColor);
        return;
    }
    showMessage(QString(), kNoticeColor);
}

void HciPane::showMessage(const QString &text, const QString &color)
{
    m_messageLabel->setStyleSheet(QStringLiteral("color: %1;").arg(color));
    m_messageLabel->setText(text);
    m_messageLabel->setToolTip(text);
}

HciFilter HciPane::filterFromBar() const
{
    HciFilter filter;
    for (auto it = m_kindBoxes.constBegin(); it != m_kindBoxes.constEnd(); ++it) {
        if (it.value()->isChecked()) {
            filter.kinds.insert(it.key());
        }
    }
    if (filter.kinds.size() == m_kindBoxes.size()) {
        filter.kinds.clear();
    }
    const QString direction = m_directionCombo->currentData().toString();
    if (!direction.isEmpty()) {
        filter.directions.insert(direction);
    }
    filter.text = m_searchEdit->text();
    return filter;
}

QString HciPane::messageText() const
{
    return m_messageLabel != nullptr ? m_messageLabel->text() : QString();
}

QString HciPane::detailText() const
{
    return m_detailView != nullptr ? m_detailView->toPlainText() : QString();
}

void HciPane::onOpenClicked()
{
    try {
        const QString path =
            m_filePicker ? m_filePicker(this) : defaultFilePicker(this);
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (m_api == nullptr || !m_api->load(path, &error)) {
            showMessage(error.isEmpty() ? QStringLiteral("打开日志失败（详见日志）") : error,
                        kErrorColor);
        }
    } catch (...) {
        qWarning() << "hci pane: opening a log failed";
        showMessage(QStringLiteral("打开日志失败（详见日志）"), kErrorColor);
    }
}

void HciPane::onFilterChanged()
{
    try {
        const HciFilter filter = filterFromBar();
        QString error;
        if (m_api == nullptr || !m_api->setFilter(filter, &error)) {
            showMessage(QStringLiteral("筛选失败：%1").arg(error), kErrorColor);
        }
    } catch (...) {
        qWarning() << "hci pane: applying the filter failed";
        showMessage(QStringLiteral("筛选失败（详见日志）"), kErrorColor);
    }
}

void HciPane::onSearchChanged(const QString &text)
{
    Q_UNUSED(text);
    m_searchTimer->start();
}

void HciPane::onSearchTimeout()
{
    onFilterChanged();
}

void HciPane::onClearFilterClicked()
{
    try {
        m_searchTimer->stop();
        for (QCheckBox *box : std::as_const(m_kindBoxes)) {
            box->blockSignals(true);
            box->setChecked(true);
            box->blockSignals(false);
        }
        m_directionCombo->blockSignals(true);
        m_directionCombo->setCurrentIndex(0);
        m_directionCombo->blockSignals(false);
        m_searchEdit->blockSignals(true);
        m_searchEdit->clear();
        m_searchEdit->blockSignals(false);
        onFilterChanged();
    } catch (...) {
        qWarning() << "hci pane: clearing the filter failed";
        showMessage(QStringLiteral("清空筛选失败（详见日志）"), kErrorColor);
    }
}

void HciPane::onSelectionChanged()
{
    if (m_updatingTable) {
        return;
    }
    try {
        showSelected();
    } catch (...) {
        qWarning() << "hci pane: showing the selected record failed";
        showMessage(QStringLiteral("显示选中记录失败（详见日志）"), kErrorColor);
    }
}

void HciPane::showSelected()
{
    const int line = m_table->currentRow();
    if (line < 0 || line >= m_shownRows.size()) {
        m_detailView->clear();
        return;
    }
    if (m_api == nullptr) {
        m_detailView->setPlainText(QStringLiteral("这条记录已不在当前日志里（日志可能已经更换）"));
        return;
    }
    const HciRecordResult result = m_api->record(m_shownRows.at(line).index);
    if (result.status == HciRecordResult::Status::Found) {
        m_detailView->setPlainText(describeDetail(result.detail));
        return;
    }
    if (result.status == HciRecordResult::Status::Missing) {
        m_detailView->setPlainText(QStringLiteral("这条记录已不在当前日志里（日志可能已经更换）"));
        return;
    }
    qWarning() << "hci pane: record failed:" << result.error;
    showMessage(QStringLiteral("显示选中记录失败（详见日志）"), kErrorColor);
}

} // namespace egt::hci
