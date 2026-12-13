#include "tools/tsprof/presentation/pane.h"

#include "core/Settings.h"
#include "tools/tsprof/application/facade.h"
#include "tools/tsprof/application/report.h"
#include "tools/tsprof/domain/protocol.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QHBoxLayout>

#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>

namespace egt::tsprof {
namespace {

const QString kErrorColor = QStringLiteral("#cf222e");
const QString kNoticeColor = QStringLiteral("#9a6700");
const QString kWarningColor = QStringLiteral("#bc4c00");

QTableWidgetItem *makeItem(const QString &text, Qt::Alignment alignment = Qt::AlignLeft)
{
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(alignment);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

QTableWidget *makeTable(QWidget *parent, const QStringList &headers)
{
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setHorizontalHeaderLabels(headers);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    return table;
}

void setRow(QTableWidget *table, int row, const QStringList &cells,
            const QVector<Qt::Alignment> &alignments = {})
{
    for (int column = 0; column < int(cells.size()); ++column) {
        const Qt::Alignment alignment = column < alignments.size() ? alignments.at(column)
                                                                   : Qt::AlignLeft;
        table->setItem(row, column, makeItem(cells.at(column), alignment));
    }
}

const Qt::Alignment kRight = Qt::AlignRight | Qt::AlignVCenter;
const Qt::Alignment kCenter = Qt::AlignHCenter | Qt::AlignVCenter;

QString channelLabel(const Analysis &analysis, quint8 channel)
{
    return QStringLiteral("%1 %2").arg(int(channel)).arg(analysis.trace.channelName(channel));
}

QString statsNumber(double value)
{
    return QString::number(value, 'f', 2);
}

QString statsTime(quint64 ticks, quint32 tickHz)
{
    return formatTicks(ticks, tickHz);
}

} // namespace

QString formatTicks(quint64 ticks, quint32 tickHz)
{
    if (tickHz == 0) {
        return QString::number(ticks);
    }
    const double seconds = double(ticks) / double(tickHz);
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

QString formatCount(quint64 value)
{
    QString digits = QString::number(value);
    for (qsizetype index = digits.size() - 3; index > 0; index -= 3) {
        digits.insert(index, QLatin1Char(','));
    }
    return digits;
}

TsprofPane::TsprofPane(ITsprofApi &api, Settings *settings, QWidget *parent)
    : TsprofPane(api, settings, FilePicker{}, ExportPicker{}, ExportPicker{}, parent)
{
}

TsprofPane::TsprofPane(ITsprofApi &api, Settings *settings, FilePicker filePicker,
                       ExportPicker csvPicker, ExportPicker jsonPicker, QWidget *parent)
    : QWidget(parent), m_api(api), m_settings(settings), m_filePicker(std::move(filePicker)),
      m_csvPicker(std::move(csvPicker)), m_jsonPicker(std::move(jsonPicker))
{
    buildUi();
    if (!m_filePicker) {
        m_filePicker = [this](QWidget *dialogParent) {
            QString start = lastPath();
            if (!start.isEmpty()) {
                start = QFileInfo(start).absolutePath();
            }
            return QFileDialog::getOpenFileName(
                dialogParent, QStringLiteral("打开 TSTRP 追踪"), start,
                QStringLiteral("TSTRP 追踪 (*.tstr *.bin);;所有文件 (*)"));
        };
    }
    if (!m_csvPicker) {
        m_csvPicker = [this](QWidget *dialogParent, const QString &suggested) {
            QString start = lastExportDir();
            if (start.isEmpty() && m_snapshot.sourcePath.has_value()) {
                start = QFileInfo(*m_snapshot.sourcePath).absolutePath();
            }
            return QFileDialog::getSaveFileName(
                dialogParent, QStringLiteral("导出区间 CSV"), QDir(start).filePath(suggested),
                QStringLiteral("CSV 文件 (*.csv);;所有文件 (*)"));
        };
    }
    if (!m_jsonPicker) {
        m_jsonPicker = [this](QWidget *dialogParent, const QString &suggested) {
            QString start = lastExportDir();
            if (start.isEmpty() && m_snapshot.sourcePath.has_value()) {
                start = QFileInfo(*m_snapshot.sourcePath).absolutePath();
            }
            return QFileDialog::getSaveFileName(
                dialogParent, QStringLiteral("导出完整报告 JSON"), QDir(start).filePath(suggested),
                QStringLiteral("JSON 文件 (*.json);;所有文件 (*)"));
        };
    }
    renderSnapshot();
}

TsprofPane::~TsprofPane() = default;

void TsprofPane::buildUi()
{
    m_openButton = new QPushButton(QStringLiteral("打开 .tstr…"), this);
    m_openButton->setToolTip(QStringLiteral("读取 TSTRP v2 会话头与 5 字节记录并剖析"));
    m_exportCsvButton = new QPushButton(QStringLiteral("导出 CSV…"), this);
    m_exportCsvButton->setToolTip(QStringLiteral("每行一个区间：通道、起止 tick、时长、是否跨丢包"));
    m_exportJsonButton = new QPushButton(QStringLiteral("导出 JSON…"), this);
    m_exportJsonButton->setToolTip(
        QStringLiteral("完整报告：会话头、通道、统计、Gap、异常与区间（最多 50000 条）"));
    m_sourceLabel = new QLabel(QStringLiteral("未加载文件"), this);
    m_sourceLabel->setMinimumWidth(120);

    auto *fileRow = new QHBoxLayout();
    fileRow->addWidget(m_openButton);
    fileRow->addWidget(m_exportCsvButton);
    fileRow->addWidget(m_exportJsonButton);
    fileRow->addSpacing(8);
    fileRow->addWidget(new QLabel(QStringLiteral("来源"), this));
    fileRow->addWidget(m_sourceLabel, 1);

    m_sessionLabel = new QLabel(QStringLiteral("未加载追踪"), this);
    m_sessionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_accountLabel = new QLabel(QString(), this);
    m_accountLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *summaryRow = new QHBoxLayout();
    summaryRow->addWidget(m_sessionLabel, 1);
    summaryRow->addWidget(m_accountLabel);

    m_errorLabel = new QLabel(this);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kErrorColor));
    m_errorLabel->hide();
    m_noticeLabel = new QLabel(this);
    m_noticeLabel->setWordWrap(true);
    m_noticeLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kNoticeColor));
    m_noticeLabel->hide();

    m_tabs = new QTabWidget(this);

    // -- overview -------------------------------------------------------------
    auto *overview = new QWidget(m_tabs);
    auto *overviewLayout = new QVBoxLayout(overview);
    auto *channelHeader = new QLabel(QStringLiteral("按通道汇总"), overview);
    channelHeader->setStyleSheet(QStringLiteral("font-weight: 600;"));
    m_channelTable = makeTable(overview,
                               {QStringLiteral("通道"), QStringLiteral("名称"),
                                QStringLiteral("类型"), QStringLiteral("事件"),
                                QStringLiteral("INSTANT"), QStringLiteral("BEGIN"),
                                QStringLiteral("END"), QStringLiteral("区间"),
                                QStringLiteral("损坏区间"), QStringLiteral("异常")});
    m_channelTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_channelTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_gapLabel = new QLabel(QStringLiteral("Gap 0 处 · 丢弃事件 0 条 · 传输丢失 0 条"), overview);
    m_gapTable = makeTable(overview,
                           {QStringLiteral("开始 (tick)"), QStringLiteral("结束 (tick)"),
                            QStringLiteral("丢弃条数"), QStringLiteral("开始时间"),
                            QStringLiteral("结束时间")});
    m_gapTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_gapTable->setMaximumHeight(220);
    m_gapNoteLabel = new QLabel(overview);
    m_gapNoteLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kWarningColor));
    m_gapNoteLabel->hide();
    overviewLayout->addWidget(channelHeader);
    overviewLayout->addWidget(m_channelTable, 3);
    overviewLayout->addWidget(m_gapLabel);
    overviewLayout->addWidget(m_gapTable, 2);
    overviewLayout->addWidget(m_gapNoteLabel);
    m_tabs->addTab(overview, QStringLiteral("概览"));

    // -- spans ----------------------------------------------------------------
    auto *spans = new QWidget(m_tabs);
    auto *spanLayout = new QVBoxLayout(spans);
    m_spanLabel = new QLabel(spans);
    m_spanTable = makeTable(spans,
                            {QStringLiteral("通道"), QStringLiteral("名称"),
                             QStringLiteral("开始 (tick)"), QStringLiteral("结束 (tick)"),
                             QStringLiteral("时长 (tick)"), QStringLiteral("时长"),
                             QStringLiteral("状态")});
    m_spanTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_spanTable->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    m_spanTable->setColumnWidth(0, 60);
    m_spanTable->setColumnWidth(2, 120);
    m_spanTable->setColumnWidth(3, 120);
    m_spanTable->setColumnWidth(4, 120);
    m_spanTable->setColumnWidth(5, 130);
    m_spanNoteLabel = new QLabel(spans);
    m_spanNoteLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kWarningColor));
    m_spanNoteLabel->hide();
    spanLayout->addWidget(m_spanLabel);
    spanLayout->addWidget(m_spanTable, 1);
    spanLayout->addWidget(m_spanNoteLabel);
    m_tabs->addTab(spans, QStringLiteral("区间"));

    // -- anomalies ------------------------------------------------------------
    auto *anomalies = new QWidget(m_tabs);
    auto *anomalyLayout = new QVBoxLayout(anomalies);
    m_anomalyLabel = new QLabel(anomalies);
    m_anomalyTable = makeTable(anomalies,
                               {QStringLiteral("类型"), QStringLiteral("通道"),
                                QStringLiteral("时刻 (tick)"), QStringLiteral("时刻"),
                                QStringLiteral("详情")});
    m_anomalyTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    m_anomalyTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_anomalyTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_anomalyTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_anomalyTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_anomalyNoteLabel = new QLabel(anomalies);
    m_anomalyNoteLabel->setStyleSheet(QStringLiteral("color: %1;").arg(kWarningColor));
    m_anomalyNoteLabel->hide();
    anomalyLayout->addWidget(m_anomalyLabel);
    anomalyLayout->addWidget(m_anomalyTable, 1);
    anomalyLayout->addWidget(m_anomalyNoteLabel);
    m_tabs->addTab(anomalies, QStringLiteral("异常"));

    // -- statistics -----------------------------------------------------------
    auto *stats = new QWidget(m_tabs);
    auto *statsLayout = new QVBoxLayout(stats);
    m_statsLabel = new QLabel(
        QStringLiteral("按通道统计正常区间时长（tick）；跨越丢包的区间已排除"), stats);
    m_statsTable = makeTable(stats,
                             {QStringLiteral("通道"), QStringLiteral("名称"),
                              QStringLiteral("样本数"), QStringLiteral("总数 (tick)"),
                              QStringLiteral("最小 (tick)"), QStringLiteral("最大 (tick)"),
                              QStringLiteral("平均 (tick)"), QStringLiteral("p50"),
                              QStringLiteral("p95"), QStringLiteral("p99"),
                              QStringLiteral("平均"), QStringLiteral("p99 时间"),
                              QStringLiteral("跨丢包")});
    m_statsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_statsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    statsLayout->addWidget(m_statsLabel);
    statsLayout->addWidget(m_statsTable, 1);
    m_tabs->addTab(stats, QStringLiteral("统计"));

    auto *root = new QVBoxLayout(this);
    root->addLayout(fileRow);
    root->addLayout(summaryRow);
    root->addWidget(m_errorLabel);
    root->addWidget(m_noticeLabel);
    root->addWidget(m_tabs, 1);

    connect(m_openButton, &QPushButton::clicked, this, &TsprofPane::onOpen);
    connect(m_exportCsvButton, &QPushButton::clicked, this, &TsprofPane::onExportCsv);
    connect(m_exportJsonButton, &QPushButton::clicked, this, &TsprofPane::onExportJson);

    updateActions();
}

void TsprofPane::applySnapshot(const TsprofSnapshot &snapshot)
{
    try {
        m_snapshot = snapshot;
        if (snapshot.error.has_value()) {
            showError(*snapshot.error);
        } else {
            m_errorLabel->clear();
            m_errorLabel->hide();
        }
        if (snapshot.loading && snapshot.pendingPath.has_value()) {
            showNotice(QStringLiteral("正在解码：%1").arg(*snapshot.pendingPath));
        } else if (snapshot.notice.has_value()) {
            showNotice(*snapshot.notice);
        } else {
            m_noticeLabel->clear();
            m_noticeLabel->hide();
        }
        renderSnapshot();
    } catch (const std::exception &exc) {
        showError(QStringLiteral("刷新时间戳剖析失败：%1").arg(QString::fromUtf8(exc.what())));
    } catch (...) {
        showError(QStringLiteral("刷新时间戳剖析失败"));
    }
}

void TsprofPane::onSnapshotsDropped(int count)
{
    showNotice(QStringLiteral("界面状态更新丢弃 %1 条（后台解码仍在进行）").arg(count));
}

void TsprofPane::renderSnapshot()
{
    renderSource();

    const std::shared_ptr<const Analysis> report = m_snapshot.report;
    updateActions();
    if (!report) {
        m_sessionLabel->setText(m_snapshot.loading ? QStringLiteral("正在解码…")
                                                   : QStringLiteral("未加载追踪"));
        m_accountLabel->clear();
        m_channelTable->setRowCount(0);
        m_gapTable->setRowCount(0);
        m_gapLabel->setText(QStringLiteral("Gap 0 处 · 丢弃事件 0 条 · 传输丢失 0 条"));
        m_gapNoteLabel->hide();
        m_spanTable->setRowCount(0);
        m_spanLabel->setText(QStringLiteral("共 0 条区间"));
        m_spanNoteLabel->hide();
        m_anomalyTable->setRowCount(0);
        m_anomalyLabel->setText(QStringLiteral("异常 0 条"));
        m_anomalyNoteLabel->hide();
        m_statsTable->setRowCount(0);
        return;
    }

    renderSummary(*report);
    renderChannels(*report);
    renderGaps(*report);
    renderSpans(*report);
    renderAnomalies(*report);
    renderStats(*report);
}

void TsprofPane::renderSource()
{
    if (m_snapshot.loading && m_snapshot.pendingPath.has_value()) {
        m_sourceLabel->setText(
            QStringLiteral("解码中：%1").arg(QFileInfo(*m_snapshot.pendingPath).fileName()));
        m_sourceLabel->setToolTip(*m_snapshot.pendingPath);
        return;
    }
    if (m_snapshot.sourcePath.has_value()) {
        m_sourceLabel->setText(QFileInfo(*m_snapshot.sourcePath).fileName());
        m_sourceLabel->setToolTip(*m_snapshot.sourcePath);
        return;
    }
    m_sourceLabel->setText(QStringLiteral("未加载文件"));
    m_sourceLabel->setToolTip(QString());
}

void TsprofPane::renderSummary(const Analysis &analysis)
{
    const Trace &trace = analysis.trace;
    QString flagsText = (trace.flags & kFlagCycleCounter) != 0
        ? QStringLiteral("CPU 周期计数")
        : QStringLiteral("通用 tick");
    if ((trace.flags & ~kFlagCycleCounter) != 0) {
        flagsText += QStringLiteral("，flags=0x%1").arg(trace.flags, 2, 16, QLatin1Char('0'));
    }
    m_sessionLabel->setText(
        QStringLiteral("TSTRP v2 · %1 Hz · %2 · start 0x%3 · %4 通道 · %5 事件 · %6 区间 · 时长 %7")
            .arg(formatCount(trace.tickHz))
            .arg(flagsText)
            .arg(trace.startTick, 8, 16, QLatin1Char('0'))
            .arg(analysis.channels.size())
            .arg(formatCount(quint64(trace.events.size())))
            .arg(formatCount(quint64(analysis.spans.size())))
            .arg(formatTicks(trace.lastTick, trace.tickHz)));
    m_accountLabel->setText(
        QStringLiteral("丢弃 %1 条 · Gap %2 处 · 传输丢失 %3 条 · 异常 %4 条 · 损坏 %5 条")
            .arg(formatCount(trace.droppedTotal))
            .arg(formatCount(quint64(trace.gaps.size())))
            .arg(formatCount(trace.lostInTransit))
            .arg(formatCount(quint64(analysis.anomalies.size()) + analysis.suppressedAnomalies))
            .arg(formatCount(analysis.corruptedSpans)));
}

void TsprofPane::renderChannels(const Analysis &analysis)
{
    m_channelTable->setRowCount(int(analysis.channels.size()));
    for (int row = 0; row < analysis.channels.size(); ++row) {
        const ChannelStat &channel = analysis.channels.at(row);
        setRow(m_channelTable, row,
               {QString::number(channel.id), channel.name, channelKindLabel(channel.kind),
                formatCount(channel.events()), formatCount(channel.instant),
                formatCount(channel.begin), formatCount(channel.end),
                formatCount(channel.spans), formatCount(channel.corruptedSpans),
                formatCount(channel.anomalies)},
               {kCenter, Qt::AlignLeft, Qt::AlignLeft, kRight, kRight, kRight, kRight, kRight,
                kRight, kRight});
    }
}

void TsprofPane::renderGaps(const Analysis &analysis)
{
    const QVector<Gap> &gaps = analysis.trace.gaps;
    m_gapLabel->setText(
        QStringLiteral("Gap %1 处 · 丢弃事件 %2 条 · 传输丢失 %3 条（由 SEQ 序号差推算）")
            .arg(formatCount(quint64(gaps.size())))
            .arg(formatCount(analysis.trace.droppedTotal))
            .arg(formatCount(analysis.trace.lostInTransit)));
    const int shown = std::min(int(gaps.size()), kGapRowLimit);
    m_gapTable->setRowCount(shown);
    for (int row = 0; row < shown; ++row) {
        const Gap &gap = gaps.at(row);
        setRow(m_gapTable, row,
               {QString::number(gap.start), QString::number(gap.end),
                formatCount(gap.dropped), formatTicks(gap.start, analysis.trace.tickHz),
                formatTicks(gap.end, analysis.trace.tickHz)},
               {kRight, kRight, kRight, kRight, kRight});
    }
    if (int(gaps.size()) > shown) {
        m_gapNoteLabel->setText(
            QStringLiteral("仅显示前 %1 处 Gap（共 %2 处）；完整列表见 JSON 导出")
                .arg(shown)
                .arg(gaps.size()));
        m_gapNoteLabel->show();
    } else {
        m_gapNoteLabel->clear();
        m_gapNoteLabel->hide();
    }
}

void TsprofPane::renderSpans(const Analysis &analysis)
{
    m_spanLabel->setText(QStringLiteral("共 %1 条区间 · %2 条跨越丢包（不参与统计）")
                             .arg(formatCount(quint64(analysis.spans.size())))
                             .arg(formatCount(analysis.corruptedSpans)));
    const int shown = std::min(int(analysis.spans.size()), kSpanRowLimit);
    m_spanTable->setRowCount(shown);
    for (int row = 0; row < shown; ++row) {
        const Span &span = analysis.spans.at(row);
        setRow(m_spanTable, row,
               {QString::number(span.channel), analysis.trace.channelName(span.channel),
                QString::number(span.begin), QString::number(span.end),
                QString::number(span.duration()),
                formatTicks(span.duration(), analysis.trace.tickHz),
                span.corrupted ? QStringLiteral("跨丢包") : QStringLiteral("正常")},
               {kCenter, Qt::AlignLeft, kRight, kRight, kRight, kRight, kCenter});
        if (span.corrupted) {
            if (QTableWidgetItem *item = m_spanTable->item(row, 6)) {
                item->setForeground(QColor(kErrorColor));
            }
        }
    }
    if (int(analysis.spans.size()) > shown) {
        m_spanNoteLabel->setText(
            QStringLiteral("仅显示前 %1 条区间（共 %2 条）；完整列表见 CSV 导出")
                .arg(shown)
                .arg(analysis.spans.size()));
        m_spanNoteLabel->show();
    } else {
        m_spanNoteLabel->clear();
        m_spanNoteLabel->hide();
    }
}

void TsprofPane::renderAnomalies(const Analysis &analysis)
{
    const quint64 total = quint64(analysis.anomalies.size()) + analysis.suppressedAnomalies;
    m_anomalyLabel->setText(QStringLiteral("异常 %1 条 · 省略 %2 条")
                                .arg(formatCount(total))
                                .arg(formatCount(analysis.suppressedAnomalies)));
    const int shown = std::min(int(analysis.anomalies.size()), kAnomalyRowLimit);
    m_anomalyTable->setRowCount(shown);
    for (int row = 0; row < shown; ++row) {
        const Anomaly &anomaly = analysis.anomalies.at(row);
        setRow(m_anomalyTable, row,
               {anomalyKindLabel(anomaly.kind), channelLabel(analysis, anomaly.channel),
                QString::number(anomaly.t), formatTicks(anomaly.t, analysis.trace.tickHz),
                anomaly.detail},
               {Qt::AlignLeft, Qt::AlignLeft, kRight, kRight, Qt::AlignLeft});
        if (QTableWidgetItem *item = m_anomalyTable->item(row, 0)) {
            item->setForeground(QColor(kErrorColor));
        }
    }
    if (int(analysis.anomalies.size()) > shown) {
        m_anomalyNoteLabel->setText(
            QStringLiteral("仅显示前 %1 条异常（共 %2 条）；完整列表见 JSON 导出")
                .arg(shown)
                .arg(analysis.anomalies.size()));
        m_anomalyNoteLabel->show();
    } else {
        m_anomalyNoteLabel->clear();
        m_anomalyNoteLabel->hide();
    }
}

void TsprofPane::renderStats(const Analysis &analysis)
{
    m_statsTable->setRowCount(int(analysis.spanStats.size()));
    for (int row = 0; row < analysis.spanStats.size(); ++row) {
        const SpanStat &stat = analysis.spanStats.at(row);
        const Stats &stats = stat.stats;
        QStringList cells;
        cells << QString::number(stat.channel) << stat.name;
        if (stats.empty()) {
            cells << QStringLiteral("0") << QStringLiteral("—") << QStringLiteral("—")
                  << QStringLiteral("—") << QStringLiteral("—") << QStringLiteral("—")
                  << QStringLiteral("—") << QStringLiteral("—") << QStringLiteral("—")
                  << QStringLiteral("—");
        } else {
            cells << formatCount(stats.count) << QString::number(stats.total)
                  << QString::number(stats.min) << QString::number(stats.max)
                  << statsNumber(stats.mean) << statsNumber(stats.p50)
                  << statsNumber(stats.p95) << statsNumber(stats.p99)
                  << statsTime(quint64(std::llround(stats.mean)), analysis.trace.tickHz)
                  << statsTime(quint64(std::llround(stats.p99)), analysis.trace.tickHz);
        }
        cells << formatCount(stat.corrupted);
        setRow(m_statsTable, row, cells,
               {kCenter, Qt::AlignLeft, kRight, kRight, kRight, kRight, kRight, kRight, kRight,
                kRight, kRight, kRight, kRight});
    }
}

void TsprofPane::updateActions()
{
    const bool hasReport = static_cast<bool>(m_snapshot.report);
    m_exportJsonButton->setEnabled(hasReport);
    m_exportCsvButton->setEnabled(hasReport && !m_snapshot.report->spans.isEmpty());
}

void TsprofPane::showError(const QString &message)
{
    if (message.isEmpty()) {
        m_errorLabel->clear();
        m_errorLabel->hide();
        return;
    }
    m_errorLabel->setText(message);
    m_errorLabel->show();
}

void TsprofPane::showNotice(const QString &message)
{
    if (message.isEmpty()) {
        m_noticeLabel->clear();
        m_noticeLabel->hide();
        return;
    }
    m_noticeLabel->setText(message);
    m_noticeLabel->show();
}

void TsprofPane::onOpen()
{
    try {
        if (!m_filePicker) {
            return;
        }
        const QString path = m_filePicker(this);
        if (path.isEmpty()) {
            return;
        }
        persistLastPath(path);
        QString error;
        if (!m_api.loadFile(path, &error)) {
            showError(error);
        }
    } catch (const std::exception &exc) {
        showError(QStringLiteral("打开追踪失败：%1").arg(QString::fromUtf8(exc.what())));
    } catch (...) {
        showError(QStringLiteral("打开追踪失败"));
    }
}

void TsprofPane::onExportCsv()
{
    try {
        if (!m_snapshot.report || !m_csvPicker) {
            showError(QStringLiteral("没有可导出的区间"));
            return;
        }
        const QString path = m_csvPicker(this, suggestedName(QStringLiteral("_spans.csv")));
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (!exportCsv(path, &error)) {
            showError(error);
            return;
        }
        persistLastExportDir(path);
        showNotice(QStringLiteral("已导出区间 CSV：%1").arg(path));
    } catch (const std::exception &exc) {
        showError(QStringLiteral("导出 CSV 失败：%1").arg(QString::fromUtf8(exc.what())));
    } catch (...) {
        showError(QStringLiteral("导出 CSV 失败"));
    }
}

void TsprofPane::onExportJson()
{
    try {
        if (!m_snapshot.report || !m_jsonPicker) {
            showError(QStringLiteral("没有可导出的报告"));
            return;
        }
        const QString path = m_jsonPicker(this, suggestedName(QStringLiteral("_report.json")));
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (!exportJson(path, &error)) {
            showError(error);
            return;
        }
        persistLastExportDir(path);
        if (m_snapshot.report->spans.size() > 50'000) {
            showNotice(QStringLiteral("已导出 JSON：%1（区间列表截断为前 50000 条）").arg(path));
        } else {
            showNotice(QStringLiteral("已导出 JSON：%1").arg(path));
        }
    } catch (const std::exception &exc) {
        showError(QStringLiteral("导出 JSON 失败：%1").arg(QString::fromUtf8(exc.what())));
    } catch (...) {
        showError(QStringLiteral("导出 JSON 失败"));
    }
}

bool TsprofPane::exportCsv(const QString &path, QString *error) const
{
    const std::shared_ptr<const Analysis> report = m_snapshot.report;
    if (!report) {
        if (error) {
            *error = QStringLiteral("没有可导出的追踪");
        }
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        }
        return false;
    }

    QByteArray buffer;
    buffer.reserve(1 << 20);
    buffer.append("\xEF\xBB\xBF", 3);
    buffer.append(spansCsvHeader().toUtf8());
    bool ok = true;
    for (const Span &span : report->spans) {
        buffer.append(spanCsvRow(*report, span).toUtf8());
        if (buffer.size() >= (1 << 20)) {
            if (file.write(buffer) != buffer.size()) {
                ok = false;
                break;
            }
            buffer.clear();
        }
    }
    if (ok && !buffer.isEmpty() && file.write(buffer) != buffer.size()) {
        ok = false;
    }
    if (!ok) {
        if (error) {
            *error = QStringLiteral("写入 %1 失败：%2").arg(path, file.errorString());
        }
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error) {
            *error = QStringLiteral("写入 %1 失败：%2").arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

bool TsprofPane::exportJson(const QString &path, QString *error) const
{
    const std::shared_ptr<const Analysis> report = m_snapshot.report;
    if (!report) {
        if (error) {
            *error = QStringLiteral("没有可导出的追踪");
        }
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        }
        return false;
    }
    const QString source = m_snapshot.sourcePath.value_or(QString());
    const QByteArray data = analysisToJson(*report, source).toJson(QJsonDocument::Indented);
    if (file.write(data) != data.size()) {
        if (error) {
            *error = QStringLiteral("写入 %1 失败：%2").arg(path, file.errorString());
        }
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error) {
            *error = QStringLiteral("写入 %1 失败：%2").arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

void TsprofPane::persistLastPath(const QString &path)
{
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("tsprof/lastPath"), path);
        m_settings->sync();
    } catch (...) {
        showNotice(QStringLiteral("无法保存上次打开的路径（设置写入失败）"));
    }
}

void TsprofPane::persistLastExportDir(const QString &path)
{
    if (m_settings == nullptr) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("tsprof/lastExportDir"),
                             QFileInfo(path).absolutePath());
        m_settings->sync();
    } catch (...) {
        // A failed settings write must not hide a successful export.
    }
}

QString TsprofPane::suggestedName(const QString &suffix) const
{
    QString base = QStringLiteral("tsprof");
    if (m_snapshot.sourcePath.has_value()) {
        const QString stem = QFileInfo(*m_snapshot.sourcePath).completeBaseName();
        if (!stem.isEmpty()) {
            base = stem;
        }
    }
    return base + suffix;
}

QString TsprofPane::lastPath() const
{
    if (m_settings == nullptr) {
        return QString();
    }
    try {
        return m_settings->stringValue(QStringLiteral("tsprof/lastPath"));
    } catch (...) {
        return QString();
    }
}

QString TsprofPane::lastExportDir() const
{
    if (m_settings == nullptr) {
        return QString();
    }
    try {
        return m_settings->stringValue(QStringLiteral("tsprof/lastExportDir"));
    } catch (...) {
        return QString();
    }
}

} // namespace egt::tsprof
