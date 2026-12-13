#include "tools/qlog/presentation/QlogPane.h"

#include "core/Settings.h"
#include "tools/qlog/application/QlogMessages.h"
#include "tools/qlog/domain/QlogFormatter.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDebug>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QStringList>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace egt::qlog {
namespace {

const QString kErrorColor = QStringLiteral("#cf222e");
const QString kNoticeColor = QStringLiteral("#9a6700");

const QString kElfFilter =
    QStringLiteral("ELF 文件 (*.elf *.axf *.out);;所有文件 (*)");
const QString kJsonFilter = QStringLiteral("JSON (*.json);;所有文件 (*)");
const QString kStreamFilter =
    QStringLiteral("日志流 (*.bin *.log *.qlog);;所有文件 (*)");

const QStringList kColumns = {QStringLiteral("时间"), QStringLiteral("级别"),
                              QStringLiteral("消息")};

const QString kHint =
    QStringLiteral("选择固件 ELF（或字典 JSON）与 QuickLog 二进制流，然后点「打开并解码」");

/// English thousands separators, as the reference CLI's f"{value:,}" does.
QString grouped(qint64 value)
{
    const bool negative = value < 0;
    QString digits = QString::number(negative ? -value : value);
    for (qsizetype index = digits.size() - 3; index > 0; index -= 3) {
        digits.insert(index, QLatin1Char(','));
    }
    return negative ? QString(QLatin1Char('-')) + digits : digits;
}

QColor severityColor(Severity severity)
{
    switch (severity) {
    case Severity::Error:
        return QColor(QStringLiteral("#cf222e"));
    case Severity::Warn:
        return QColor(QStringLiteral("#9a6700"));
    case Severity::Info:
        return QColor(QStringLiteral("#0969da"));
    case Severity::Debug:
        return QColor(QStringLiteral("#6e7781"));
    }
    return QColor();
}

} // namespace

QlogPane::QlogPane(QlogApi *api, QWidget *parent, QlogPickers pickers,
                   std::shared_ptr<Settings> settings)
    : QWidget(parent), m_api(api), m_pickers(std::move(pickers)),
      m_settings(std::move(settings))
{
    if (!m_pickers.open) {
        m_pickers.open = [](QWidget *dialogParent, const QString &caption,
                            const QString &filter) {
            return QFileDialog::getOpenFileName(dialogParent, caption, QString(), filter);
        };
    }
    if (!m_pickers.saveJson) {
        m_pickers.saveJson = [](QWidget *dialogParent, const QString &suggestedName) {
            return QFileDialog::getSaveFileName(dialogParent, QStringLiteral("导出字典 JSON"),
                                                suggestedName, QStringLiteral("JSON (*.json)"));
        };
    }
    buildUi();
    applySettings();
}

void QlogPane::buildUi()
{
    m_elfEdit = new QLineEdit(this);
    m_elfEdit->setPlaceholderText(QStringLiteral("固件 ELF 路径（符号表 / .qlog_str）"));
    m_elfEdit->setClearButtonEnabled(true);
    m_browseElfButton = new QPushButton(QStringLiteral("浏览…"), this);

    m_jsonEdit = new QLineEdit(this);
    m_jsonEdit->setPlaceholderText(QStringLiteral("可选：已导出的字典 JSON（优先于 ELF）"));
    m_jsonEdit->setClearButtonEnabled(true);
    m_browseJsonButton = new QPushButton(QStringLiteral("浏览…"), this);

    m_streamEdit = new QLineEdit(this);
    m_streamEdit->setPlaceholderText(QStringLiteral("QuickLog 二进制流文件（.bin）"));
    m_streamEdit->setClearButtonEnabled(true);
    m_browseStreamButton = new QPushButton(QStringLiteral("浏览…"), this);
    m_openButton = new QPushButton(QStringLiteral("打开并解码"), this);
    m_openButton->setDefault(true);

    auto *row0 = new QHBoxLayout();
    row0->addWidget(new QLabel(QStringLiteral("ELF"), this));
    row0->addWidget(m_elfEdit, 1);
    row0->addWidget(m_browseElfButton);
    row0->addWidget(new QLabel(QStringLiteral("字典 JSON"), this));
    row0->addWidget(m_jsonEdit, 1);
    row0->addWidget(m_browseJsonButton);

    auto *row1 = new QHBoxLayout();
    row1->addWidget(new QLabel(QStringLiteral("流文件"), this));
    row1->addWidget(m_streamEdit, 1);
    row1->addWidget(m_browseStreamButton);
    row1->addWidget(m_openButton);

    // -- protocol configuration ------------------------------------------------
    m_timestampBox = new QCheckBox(QStringLiteral("帧含时间戳"), this);
    m_timestampBox->setToolTip(
        QStringLiteral("QLOG_CFG_TIMESTAMP：载荷尾部有时间戳（改配置后需重新打开）"));
    m_tsBytesCombo = new QComboBox(this);
    for (int value : {1, 2, 4, 8}) {
        m_tsBytesCombo->addItem(QStringLiteral("%1 字节").arg(value), value);
    }
    m_longBytesCombo = new QComboBox(this);
    for (int value : {4, 8}) {
        m_longBytesCombo->addItem(QStringLiteral("%1 字节").arg(value), value);
    }
    m_ptrBytesCombo = new QComboBox(this);
    for (int value : {4, 8}) {
        m_ptrBytesCombo->addItem(QStringLiteral("%1 字节").arg(value), value);
    }
    // Firmware defaults (wire format §6): 4-byte timestamp, long and pointer.
    for (QComboBox *combo : {m_tsBytesCombo, m_longBytesCombo, m_ptrBytesCombo}) {
        const int index = combo->findData(4);
        if (index >= 0) {
            combo->setCurrentIndex(index);
        }
    }
    m_exportDictionaryButton = new QPushButton(QStringLiteral("导出字典 JSON…"), this);
    m_clearFilterButton = new QPushButton(QStringLiteral("清空筛选"), this);

    auto *row2 = new QHBoxLayout();
    row2->addWidget(m_timestampBox);
    row2->addWidget(new QLabel(QStringLiteral("时间戳"), this));
    row2->addWidget(m_tsBytesCombo);
    row2->addWidget(new QLabel(QStringLiteral("long"), this));
    row2->addWidget(m_longBytesCombo);
    row2->addWidget(new QLabel(QStringLiteral("指针"), this));
    row2->addWidget(m_ptrBytesCombo);
    row2->addStretch(1);
    row2->addWidget(new QLabel(QStringLiteral("级别"), this));
    for (int severity = 0; severity < kSeverityCount; ++severity) {
        auto *box = new QCheckBox(severityName(static_cast<Severity>(severity)), this);
        box->setChecked(true);
        box->setToolTip(QStringLiteral("按严重级别筛选"));
        connect(box, &QCheckBox::toggled, this, [this](bool) { onFilterChanged(); });
        m_severityBoxes.append(box);
        row2->addWidget(box);
    }
    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setPlaceholderText(QStringLiteral("筛选：消息文本（不区分大小写）"));
    m_searchEdit->setClearButtonEnabled(true);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &QlogPane::onSearchChanged);
    row2->addWidget(m_searchEdit, 1);
    row2->addWidget(m_exportDictionaryButton);

    m_statsLabel = new QLabel(QStringLiteral("帧 0 · CRC 错 0 · 重同步 0 · 丢弃 0 字节"), this);
    m_messageLabel = new QLabel(QString(), this);
    m_messageLabel->setWordWrap(true);

    auto *statsRow = new QHBoxLayout();
    statsRow->addWidget(m_statsLabel, 1);
    statsRow->addWidget(m_clearFilterButton);

    m_table = new QTableWidget(0, kColumns.size(), this);
    m_table->setHorizontalHeaderLabels(kColumns);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setAlternatingRowColors(true);
    m_table->setSortingEnabled(false);
    QHeaderView *header = m_table->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(2, QHeaderView::Stretch);

    m_logView = new QPlainTextEdit(this);
    m_logView->setReadOnly(true);
    m_logView->setPlaceholderText(QStringLiteral("字典来源、解码结果与导出记录"));
    m_logView->setMaximumBlockCount(500);
    m_logView->setMinimumHeight(70);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(m_table);
    splitter->addWidget(m_logView);
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row0);
    layout->addLayout(row1);
    layout->addLayout(row2);
    layout->addLayout(statsRow);
    layout->addWidget(m_messageLabel);
    layout->addWidget(splitter, 1);

    m_searchTimer = new QTimer(this);
    m_searchTimer->setSingleShot(true);
    m_searchTimer->setInterval(250);
    connect(m_searchTimer, &QTimer::timeout, this, &QlogPane::onSearchTimeout);

    connect(m_browseElfButton, &QPushButton::clicked, this, &QlogPane::onBrowseElf);
    connect(m_browseJsonButton, &QPushButton::clicked, this, &QlogPane::onBrowseDictionaryJson);
    connect(m_browseStreamButton, &QPushButton::clicked, this, &QlogPane::onBrowseStream);
    connect(m_openButton, &QPushButton::clicked, this, &QlogPane::onOpenClicked);
    connect(m_exportDictionaryButton, &QPushButton::clicked, this,
            &QlogPane::onExportDictionary);
    connect(m_clearFilterButton, &QPushButton::clicked, this, &QlogPane::onClearFilterClicked);

    showMessage(kHint, kNoticeColor);
}

void QlogPane::applySettings()
{
    if (!m_settings) {
        return;
    }
    m_elfEdit->setText(m_settings->stringValue(QStringLiteral("qlog/elfPath")));
    m_jsonEdit->setText(m_settings->stringValue(QStringLiteral("qlog/dictionaryJsonPath")));
    m_streamEdit->setText(m_settings->stringValue(QStringLiteral("qlog/streamPath")));
    m_timestampBox->setChecked(m_settings->boolValue(QStringLiteral("qlog/timestamp"), false));
    const auto selectData = [](QComboBox *combo, int value) {
        const int index = combo->findData(value);
        if (index >= 0) {
            combo->setCurrentIndex(index);
        }
    };
    selectData(m_tsBytesCombo, m_settings->intValue(QStringLiteral("qlog/tsBytes"), 4));
    selectData(m_longBytesCombo, m_settings->intValue(QStringLiteral("qlog/longBytes"), 4));
    selectData(m_ptrBytesCombo, m_settings->intValue(QStringLiteral("qlog/ptrBytes"), 4));
}

void QlogPane::persistPaths()
{
    if (!m_settings) {
        return;
    }
    try {
        m_settings->setValue(QStringLiteral("qlog/elfPath"), m_elfEdit->text().trimmed());
        m_settings->setValue(QStringLiteral("qlog/dictionaryJsonPath"),
                             m_jsonEdit->text().trimmed());
        m_settings->setValue(QStringLiteral("qlog/streamPath"), m_streamEdit->text().trimmed());
        m_settings->setValue(QStringLiteral("qlog/timestamp"), m_timestampBox->isChecked());
        m_settings->setValue(QStringLiteral("qlog/tsBytes"),
                             m_tsBytesCombo->currentData().toInt());
        m_settings->setValue(QStringLiteral("qlog/longBytes"),
                             m_longBytesCombo->currentData().toInt());
        m_settings->setValue(QStringLiteral("qlog/ptrBytes"),
                             m_ptrBytesCombo->currentData().toInt());
    } catch (...) {
        qWarning() << "qlog pane: saving the settings failed";
    }
}

ProtocolConfig QlogPane::protocolConfig() const
{
    ProtocolConfig config;
    config.timestamp = m_timestampBox->isChecked();
    config.tsBytes = m_tsBytesCombo->currentData().toInt();
    config.longBytes = m_longBytesCombo->currentData().toInt();
    config.ptrBytes = m_ptrBytesCombo->currentData().toInt();
    return config;
}

QlogFilter QlogPane::filterFromBar() const
{
    QlogFilter filter;
    for (int severity = 0; severity < m_severityBoxes.size(); ++severity) {
        if (m_severityBoxes.at(severity)->isChecked()) {
            filter.severities.insert(severity);
        }
    }
    if (filter.severities.size() >= kSeverityCount) {
        filter.severities.clear();
    }
    filter.text = m_searchEdit->text();
    return filter;
}

QCheckBox *QlogPane::severityBox(int severity) const
{
    if (severity < 0 || severity >= m_severityBoxes.size()) {
        return nullptr;
    }
    return m_severityBoxes.at(severity);
}

void QlogPane::applySnapshot(const QlogSnapshotPtr &snapshot)
{
    m_snapshot = snapshot;
    if (snapshot == nullptr) {
        return;
    }
    syncStats(*snapshot);
    syncTable(*snapshot);
    syncMessage(*snapshot);
}

void QlogPane::applyProgress(const QlogSnapshotPtr &snapshot)
{
    m_snapshot = snapshot;
    if (snapshot == nullptr) {
        return;
    }
    syncStats(*snapshot);
    syncMessage(*snapshot);
}

void QlogPane::showOverflow(int dropped)
{
    showMessage(QStringLiteral("显示更新过快，已丢弃 %1 条刷新（解码不受影响）").arg(dropped),
                kNoticeColor);
}

void QlogPane::syncStats(const QlogSnapshot &snapshot)
{
    const QlogStats &stats = snapshot.stats;
    QString text = QStringLiteral("帧 ok %1 · CRC 错 %2 · 重同步 %3 · 丢弃 %4 字节 · 未知 ID %5 · 参数不符 %6 · 记录 %7/%8 · 字典 %9")
                       .arg(grouped(qint64(stats.framesOk)), grouped(qint64(stats.crcErrors)),
                            grouped(qint64(stats.resyncs)), grouped(qint64(stats.bytesDropped)),
                            grouped(qint64(stats.unknownIds)),
                            grouped(qint64(stats.argMismatches)),
                            grouped(qint64(stats.recordsKept)),
                            grouped(qint64(stats.recordsTotal)))
                       .arg(grouped(qint64(stats.dictionaryCount)));
    if (snapshot.rowsTruncated) {
        text += QStringLiteral(" · 显示 %1/%2 行")
                    .arg(grouped(qint64(snapshot.rows.size())))
                    .arg(grouped(qint64(snapshot.matches)));
    }
    m_statsLabel->setText(text);
    m_statsLabel->setToolTip(text);
}

void QlogPane::syncTable(const QlogSnapshot &snapshot)
{
    const QVector<QlogRow> rows = snapshot.rows;
    if (rows == m_shownRows) {
        return;
    }
    m_shownRows = rows;
    m_table->setUpdatesEnabled(false);
    m_table->blockSignals(true);
    m_table->clearContents();
    m_table->setRowCount(rows.size());
    for (qsizetype line = 0; line < rows.size(); ++line) {
        const QlogRow &row = rows.at(line);
        const QString timeText =
            row.timestamp.has_value() ? formatTimestamp(*row.timestamp) : QString();
        const QString severityText = severityName(row.severity);
        auto *timeItem = new QTableWidgetItem(timeText);
        auto *severityItem = new QTableWidgetItem(severityText);
        severityItem->setForeground(severityColor(row.severity));
        auto *messageItem = new QTableWidgetItem(row.message);
        messageItem->setToolTip(row.message);
        m_table->setItem(line, 0, timeItem);
        m_table->setItem(line, 1, severityItem);
        m_table->setItem(line, 2, messageItem);
    }
    m_table->blockSignals(false);
    m_table->setUpdatesEnabled(true);
}

void QlogPane::syncMessage(const QlogSnapshot &snapshot)
{
    if (snapshot.state == QlogState::Error) {
        showMessage(snapshot.error.isEmpty() ? QStringLiteral("解码失败") : snapshot.error,
                    kErrorColor);
        if (snapshot.error != m_lastNotice) {
            m_lastNotice = snapshot.error;
            appendLog(QStringLiteral("失败：%1").arg(snapshot.error));
        }
        return;
    }
    if (snapshot.state == QlogState::Loading) {
        showMessage(QStringLiteral("正在解码… 已解码 %1 帧（%2 字节）")
                        .arg(grouped(qint64(snapshot.progressRecords)))
                        .arg(grouped(qint64(snapshot.progressBytes))),
                    kNoticeColor);
        return;
    }
    if (snapshot.state == QlogState::Idle) {
        showMessage(kHint, kNoticeColor);
        return;
    }

    QStringList notices;
    if (!snapshot.error.isEmpty()) {
        notices.append(snapshot.error);
    }
    if (!snapshot.notice.isEmpty()) {
        notices.append(snapshot.notice);
    }
    if (snapshot.rowsTruncated) {
        notices.append(QStringLiteral("共 %1 条匹配，只显示前 %2 行（已截断）")
                           .arg(grouped(qint64(snapshot.matches)))
                           .arg(grouped(qint64(snapshot.rows.size()))));
    }
    if (!notices.isEmpty()) {
        showMessage(notices.join(QStringLiteral("；")),
                    snapshot.error.isEmpty() ? kNoticeColor : kErrorColor);
    } else if (snapshot.stats.recordsTotal == 0) {
        showMessage(QStringLiteral("流里没有解析出记录"), kNoticeColor);
    } else if (!snapshot.filter.isEmpty() && snapshot.matches == 0) {
        showMessage(QStringLiteral("没有匹配的记录"), kNoticeColor);
    } else {
        showMessage(QString(), kNoticeColor);
    }

    if (snapshot.state == QlogState::Ready && snapshot.notice != m_lastNotice) {
        m_lastNotice = snapshot.notice;
        if (!snapshot.notice.isEmpty()) {
            appendLog(snapshot.notice);
        }
    }
}

void QlogPane::showMessage(const QString &text, const QString &color)
{
    m_messageLabel->setStyleSheet(QStringLiteral("color: %1;").arg(color));
    m_messageLabel->setText(text);
    m_messageLabel->setToolTip(text);
}

void QlogPane::appendLog(const QString &text)
{
    m_logView->appendPlainText(
        QStringLiteral("[%1] %2").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                                      text));
}

QString QlogPane::messageText() const
{
    return m_messageLabel != nullptr ? m_messageLabel->text() : QString();
}

QString QlogPane::logText() const
{
    return m_logView != nullptr ? m_logView->toPlainText() : QString();
}

void QlogPane::onOpenClicked()
{
    try {
        const ProtocolConfig config = protocolConfig();
        const QString problem = configError(config);
        if (!problem.isEmpty()) {
            showMessage(messages::configInvalid(problem), kErrorColor);
            return;
        }
        QString error;
        if (m_api == nullptr
            || !m_api->open(m_elfEdit->text().trimmed(), m_jsonEdit->text().trimmed(),
                            m_streamEdit->text().trimmed(), config, &error)) {
            showMessage(error.isEmpty() ? QStringLiteral("打开失败（详见日志）") : error,
                        kErrorColor);
            return;
        }
        persistPaths();
        appendLog(QStringLiteral("开始解码：%1").arg(
            m_streamEdit->text().trimmed().isEmpty() ? QStringLiteral("（仅加载字典）")
                                                     : m_streamEdit->text().trimmed()));
    } catch (...) {
        qWarning() << "qlog pane: opening a stream failed";
        showMessage(QStringLiteral("打开失败（详见日志）"), kErrorColor);
    }
}

void QlogPane::browseInto(QLineEdit *edit, const QString &caption, const QString &filter)
{
    try {
        const QString path = m_pickers.open ? m_pickers.open(this, caption, filter) : QString();
        if (!path.isEmpty()) {
            edit->setText(path);
        }
    } catch (...) {
        qWarning() << "qlog pane: the file dialog failed";
        showMessage(QStringLiteral("选择文件失败（详见日志）"), kErrorColor);
    }
}

void QlogPane::onBrowseElf()
{
    browseInto(m_elfEdit, QStringLiteral("打开固件 ELF"), kElfFilter);
}

void QlogPane::onBrowseDictionaryJson()
{
    browseInto(m_jsonEdit, QStringLiteral("打开字典 JSON"), kJsonFilter);
}

void QlogPane::onBrowseStream()
{
    browseInto(m_streamEdit, QStringLiteral("打开 QuickLog 二进制流"), kStreamFilter);
}

void QlogPane::onExportDictionary()
{
    try {
        const QString path = m_pickers.saveJson
            ? m_pickers.saveJson(this, QStringLiteral("qlog_dictionary.json"))
            : QString();
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (m_api == nullptr || !m_api->exportDictionary(path, &error)) {
            showMessage(error.isEmpty() ? QStringLiteral("导出字典失败") : error, kErrorColor);
            return;
        }
        appendLog(QStringLiteral("已请求导出字典到 %1").arg(path));
    } catch (...) {
        qWarning() << "qlog pane: exporting the dictionary failed";
        showMessage(QStringLiteral("导出字典失败（详见日志）"), kErrorColor);
    }
}

void QlogPane::onFilterChanged()
{
    try {
        const QlogFilter filter = filterFromBar();
        QString error;
        if (m_api == nullptr || !m_api->setFilter(filter, &error)) {
            showMessage(QStringLiteral("筛选失败：%1").arg(error), kErrorColor);
        }
    } catch (...) {
        qWarning() << "qlog pane: applying the filter failed";
        showMessage(QStringLiteral("筛选失败（详见日志）"), kErrorColor);
    }
}

void QlogPane::onSearchChanged(const QString &text)
{
    Q_UNUSED(text);
    m_searchTimer->start();
}

void QlogPane::onSearchTimeout()
{
    onFilterChanged();
}

void QlogPane::onClearFilterClicked()
{
    try {
        m_searchTimer->stop();
        for (QCheckBox *box : std::as_const(m_severityBoxes)) {
            box->blockSignals(true);
            box->setChecked(true);
            box->blockSignals(false);
        }
        m_searchEdit->blockSignals(true);
        m_searchEdit->clear();
        m_searchEdit->blockSignals(false);
        onFilterChanged();
    } catch (...) {
        qWarning() << "qlog pane: clearing the filter failed";
        showMessage(QStringLiteral("清空筛选失败（详见日志）"), kErrorColor);
    }
}

} // namespace egt::qlog
