#include "tools/autotest/presentation/Pane.h"

#include "tools/autotest/application/Messages.h"
#include "tools/autotest/domain/Hex.h"
#include "tools/autotest/presentation/FlowEditor.h"
#include "tools/autotest/presentation/OpenSerialDialog.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>

namespace egt::autotest {
namespace {

constexpr int MAX_TABLE_ROWS = 5000;
constexpr int MAX_TRANSCRIPT_BLOCKS = 20000;
constexpr int MAX_CELL_CHARS = 120;
constexpr int MAX_TRANSCRIPT_CHARS = 400;

const char *kDefaultPlan = R"({
  "name": "示例产测",
  "encoding": "utf-8",
  "steps": [
    {"name": "握手", "send": "AT\r\n", "expect": "OK", "timeout_ms": 1000},
    {"name": "读版本", "send": "AT+VER?\r\n", "expect": "VER=", "timeout_ms": 1000, "retries": 1},
    {"name": "等待稳定", "delay_ms": 300}
  ]
}
)";

QString preview(const QByteArray &data)
{
    if (data.isEmpty()) {
        return {};
    }
    const QByteArray shown = data.left(32);
    QString text = formatHex(shown);
    if (data.size() > shown.size()) {
        text += QStringLiteral(" …");
    }
    return text.left(MAX_CELL_CHARS);
}

QString repr(const QString &text)
{
    QString escaped = text;
    escaped.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
    escaped.replace(QStringLiteral("\r"), QStringLiteral("\\r"));
    escaped.replace(QStringLiteral("\n"), QStringLiteral("\\n"));
    escaped.replace(QStringLiteral("'"), QStringLiteral("\\'"));
    return QStringLiteral("'%1'").arg(escaped);
}

} // namespace

AutotestPane::AutotestPane(AutotestApi *api, QWidget *parent,
                           std::function<QString()> filePicker,
                           std::function<QString()> savePicker)
    : QWidget(parent),
      m_api(api),
      m_filePicker(std::move(filePicker)),
      m_savePicker(std::move(savePicker))
{
    if (!m_filePicker) {
        m_filePicker = [this]() { return defaultFilePicker(); };
    }
    if (!m_savePicker) {
        m_savePicker = [this]() { return defaultSavePicker(); };
    }

    // ---- source row -------------------------------------------------------
    sessionCombo = new QComboBox(this);
    sessionCombo->setMinimumWidth(220);
    connect(sessionCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &AutotestPane::onSessionSelected);
    refreshButton = new QPushButton(QStringLiteral("刷新"), this);
    openButton = new QPushButton(QStringLiteral("打开串口…"), this);
    detachButton = new QPushButton(QStringLiteral("断开"), this);
    sourceStatus = new QLabel(QStringLiteral("未选择串口会话"), this);
    connect(refreshButton, &QPushButton::clicked, this, &AutotestPane::refreshSessions);
    connect(openButton, &QPushButton::clicked, this, &AutotestPane::onOpenSerial);
    connect(detachButton, &QPushButton::clicked, this, &AutotestPane::onDetach);

    auto *sourceRow = new QHBoxLayout();
    sourceRow->addWidget(new QLabel(QStringLiteral("串口会话"), this));
    sourceRow->addWidget(sessionCombo, 1);
    sourceRow->addWidget(refreshButton);
    sourceRow->addWidget(openButton);
    sourceRow->addWidget(detachButton);
    sourceRow->addWidget(sourceStatus);

    // ---- plan -------------------------------------------------------------
    planEdit = new QPlainTextEdit(this);
    planEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    planEdit->setPlaceholderText(
        QStringLiteral("JSON 产测计划：send / expect / timeout_ms / retries …"));
    planEdit->setMinimumHeight(150);
    planEdit->setMaximumBlockCount(MAX_TRANSCRIPT_BLOCKS);
    planEdit->setPlainText(QString::fromUtf8(kDefaultPlan));

    validateButton = new QPushButton(QStringLiteral("校验"), this);
    loadButton = new QPushButton(QStringLiteral("加载…"), this);
    saveButton = new QPushButton(QStringLiteral("保存…"), this);
    visualButton = new QPushButton(QStringLiteral("可视化编辑…"), this);
    planStatus = new QLabel(QString(), this);
    connect(validateButton, &QPushButton::clicked, this, &AutotestPane::onValidate);
    connect(loadButton, &QPushButton::clicked, this, &AutotestPane::onLoadPlan);
    connect(saveButton, &QPushButton::clicked, this, &AutotestPane::onSavePlan);
    connect(visualButton, &QPushButton::clicked, this, &AutotestPane::onVisualEdit);

    auto *planRow = new QHBoxLayout();
    planRow->addWidget(new QLabel(QStringLiteral("产测计划（JSON）"), this));
    planRow->addWidget(planStatus, 1);
    planRow->addWidget(validateButton);
    planRow->addWidget(visualButton);
    planRow->addWidget(loadButton);
    planRow->addWidget(saveButton);

    // ---- run controls -----------------------------------------------------
    startButton = new QPushButton(QStringLiteral("开始"), this);
    stopButton = new QPushButton(QStringLiteral("停止"), this);
    stopButton->setEnabled(false);
    repeatSpin = new QSpinBox(this);
    repeatSpin->setRange(1, 10000);
    repeatSpin->setValue(1);
    repeatSpin->setToolTip(QStringLiteral("整套计划重复执行的次数（例如逐台产测）"));
    stopOnFailCheck = new QCheckBox(QStringLiteral("失败即停"), this);
    stopOnFailCheck->setChecked(true);
    runStatus = new QLabel(QStringLiteral("空闲"), this);
    summaryLabel = new QLabel(QString(), this);
    connect(startButton, &QPushButton::clicked, this, &AutotestPane::onStart);
    connect(stopButton, &QPushButton::clicked, this, &AutotestPane::onStop);

    auto *runRow = new QHBoxLayout();
    runRow->addWidget(startButton);
    runRow->addWidget(stopButton);
    runRow->addWidget(new QLabel(QStringLiteral("重复"), this));
    runRow->addWidget(repeatSpin);
    runRow->addWidget(new QLabel(QStringLiteral("次"), this));
    runRow->addWidget(stopOnFailCheck);
    runRow->addWidget(runStatus, 1);
    runRow->addWidget(summaryLabel);

    // ---- results / transcript --------------------------------------------
    resultTable = new QTableWidget(0, 7, this);
    resultTable->setHorizontalHeaderLabels(
        {QStringLiteral("轮次"), QStringLiteral("步骤"), QStringLiteral("结果"),
         QStringLiteral("耗时"), QStringLiteral("发送"), QStringLiteral("回复"),
         QStringLiteral("错误")});
    resultTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resultTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    resultTable->verticalHeader()->setVisible(false);
    resultTable->horizontalHeader()->setStretchLastSection(true);

    transcriptView = new QPlainTextEdit(this);
    transcriptView->setReadOnly(true);
    transcriptView->setLineWrapMode(QPlainTextEdit::NoWrap);
    transcriptView->setMaximumBlockCount(MAX_TRANSCRIPT_BLOCKS);
    transcriptView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    tabs = new QTabWidget(this);
    tabs->setDocumentMode(true);
    tabs->addTab(resultTable, QStringLiteral("结果"));
    tabs->addTab(transcriptView, QStringLiteral("收发记录"));

    // ---- report + errors --------------------------------------------------
    reportLabel = new QLabel(QStringLiteral("报告：尚未生成"), this);
    reportLabel->setWordWrap(true);
    openReportButton = new QPushButton(QStringLiteral("打开报告目录"), this);
    openReportButton->setEnabled(false);
    connect(openReportButton, &QPushButton::clicked, this, &AutotestPane::onOpenReport);
    errorLabel = new QLabel(QString(), this);
    errorLabel->setWordWrap(true);
    errorLabel->setStyleSheet(QStringLiteral("QLabel { color: #cf222e; }"));

    auto *reportRow = new QHBoxLayout();
    reportRow->addWidget(reportLabel, 1);
    reportRow->addWidget(openReportButton);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(sourceRow);
    layout->addLayout(planRow);
    layout->addWidget(planEdit);
    layout->addLayout(runRow);
    layout->addWidget(tabs, 1);
    layout->addLayout(reportRow);
    layout->addWidget(errorLabel);

    refreshSessions();
    applyEnabled(RunState::Idle);
}

QString AutotestPane::defaultFilePicker() const
{
    const QString path = QFileDialog::getOpenFileName(
        const_cast<AutotestPane *>(this), QStringLiteral("加载产测计划"), QString(),
        QStringLiteral("JSON 计划 (*.json);;所有文件 (*)"));
    return path;
}

QString AutotestPane::defaultSavePicker() const
{
    return QFileDialog::getSaveFileName(const_cast<AutotestPane *>(this),
                                        QStringLiteral("保存产测计划"),
                                        QStringLiteral("autotest_plan.json"),
                                        QStringLiteral("JSON 计划 (*.json);;所有文件 (*)"));
}

void AutotestPane::refreshSessions()
{
    if (m_api == nullptr) {
        return;
    }
    const QString current = sessionCombo->currentData().toString();
    QList<SourceChoice> sessions;
    try {
        sessions = m_api->listSessions();
    } catch (const std::exception &error) {
        showError(QStringLiteral("刷新串口会话失败：%1")
                      .arg(QString::fromStdString(error.what())));
        return;
    }
    sessionCombo->blockSignals(true);
    sessionCombo->clear();
    for (const SourceChoice &choice : sessions) {
        const QString suffix =
            choice.isOpen ? QString() : QStringLiteral("（打开中）");
        sessionCombo->addItem(choice.label + suffix, choice.sessionId);
    }
    const int index = sessionCombo->findData(current);
    if (index >= 0) {
        sessionCombo->setCurrentIndex(index);
    }
    sessionCombo->blockSignals(false);
    detachButton->setEnabled(!sessions.isEmpty());
    if (sessions.isEmpty()) {
        sourceStatus->setText(QStringLiteral("没有可用的串口会话"));
    }
}

void AutotestPane::onSessionSelected(int index)
{
    Q_UNUSED(index);
    if (m_api == nullptr || m_attaching) {
        return;
    }
    const QString sessionId = sessionCombo->currentData().toString();
    if (sessionId.isEmpty()) {
        return;
    }
    m_attaching = true;
    try {
        m_api->attach(sessionId);
        sourceStatus->setText(QStringLiteral("已连接：%1").arg(sessionCombo->currentText()));
        showError(QString());
    } catch (const std::exception &error) {
        showError(QStringLiteral("连接串口会话失败：%1")
                      .arg(QString::fromStdString(error.what())));
        sourceStatus->setText(QStringLiteral("未连接"));
    }
    m_attaching = false;
}

void AutotestPane::onOpenSerial()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        OpenSerialDialog dialog(this);
        if (dialog.exec() != QDialog::Accepted) {
            return;
        }
        const QString endpoint = dialog.endpoint();
        if (endpoint.isEmpty()) {
            return;
        }
        m_api->openSerial(endpoint, dialog.baudrate(), dialog.label());
        refreshSessions();
        const RunSnapshot snapshot = m_api->snapshot();
        if (snapshot.sourceId.has_value()) {
            const int index = sessionCombo->findData(*snapshot.sourceId);
            if (index >= 0) {
                sessionCombo->blockSignals(true);
                sessionCombo->setCurrentIndex(index);
                sessionCombo->blockSignals(false);
            }
        }
        sourceStatus->setText(QStringLiteral("已打开：%1").arg(endpoint));
        showError(QString());
    } catch (const std::exception &error) {
        showError(QStringLiteral("打开串口失败：%1")
                      .arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onDetach()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        m_api->detach();
        sourceStatus->setText(QStringLiteral("未选择串口会话"));
        showError(QString());
    } catch (const std::exception &error) {
        showError(QStringLiteral("断开串口会话失败：%1")
                      .arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onValidate()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        const TestPlan plan = m_api->loadPlan(planEdit->toPlainText());
        planStatus->setText(
            QStringLiteral("✓ %1：%2 个步骤").arg(plan.name).arg(plan.steps.size()));
        showError(QString());
    } catch (const std::exception &error) {
        planStatus->setText(QStringLiteral("计划无效"));
        showError(QStringLiteral("计划无效：%1").arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onVisualEdit()
{
    try {
        FlowEditorDialog dialog(planEdit->toPlainText(), this);
        if (dialog.exec() == QDialog::Accepted) {
            planEdit->setPlainText(dialog.planText());
            planStatus->setText(QStringLiteral("已从可视化编辑器更新"));
            showError(QString());
        }
    } catch (const std::exception &error) {
        showError(QStringLiteral("可视化编辑失败：%1")
                      .arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onLoadPlan()
{
    try {
        const QString path = m_filePicker();
        if (path.isEmpty()) {
            return;
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            throw std::runtime_error(file.errorString().toStdString());
        }
        planEdit->setPlainText(QString::fromUtf8(file.readAll()));
        planStatus->setText(QStringLiteral("已加载 %1").arg(QFileInfo(path).fileName()));
        showError(QString());
    } catch (const std::exception &error) {
        showError(QStringLiteral("加载计划失败：%1")
                      .arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onSavePlan()
{
    try {
        const QString path = m_savePicker();
        if (path.isEmpty()) {
            return;
        }
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            throw std::runtime_error(file.errorString().toStdString());
        }
        file.write(planEdit->toPlainText().toUtf8());
        planStatus->setText(QStringLiteral("已保存 %1").arg(QFileInfo(path).fileName()));
        showError(QString());
    } catch (const std::exception &error) {
        showError(QStringLiteral("保存计划失败：%1")
                      .arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onStart()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        m_api->start(planEdit->toPlainText(), repeatSpin->value(),
                     stopOnFailCheck->isChecked());
        showError(QString());
    } catch (const std::exception &error) {
        showError(QStringLiteral("无法开始产测：%1")
                      .arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onStop()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        m_api->stop();
    } catch (const std::exception &error) {
        showError(QStringLiteral("停止产测失败：%1")
                      .arg(QString::fromStdString(error.what())));
    }
}

void AutotestPane::onOpenReport()
{
    if (!m_reportDir.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_reportDir));
    }
}

void AutotestPane::applySnapshot(const RunSnapshot &snapshot)
{
    if (snapshot.state == RunState::Running && snapshot.startedNs != m_lastRunStarted) {
        m_lastRunStarted = snapshot.startedNs;
        clearRunView();
    }
    if (snapshot.sourceId.has_value()) {
        const int index = sessionCombo->findData(*snapshot.sourceId);
        if (index >= 0 && index != sessionCombo->currentIndex()) {
            sessionCombo->blockSignals(true);
            sessionCombo->setCurrentIndex(index);
            sessionCombo->blockSignals(false);
        }
        sourceStatus->setText(QStringLiteral("已连接：%1")
                                  .arg(snapshot.sourceLabel.value_or(*snapshot.sourceId)));
    }
    applyEnabled(snapshot.state);
    if (snapshot.totalSteps > 0) {
        QString progress =
            QStringLiteral("轮次 %1/%2 · 步骤 %3/%4")
                .arg(snapshot.iteration)
                .arg(snapshot.totalIterations)
                .arg(std::min(snapshot.stepIndex + 1, snapshot.totalSteps))
                .arg(snapshot.totalSteps);
        if (!snapshot.currentStep.isEmpty()) {
            progress += QStringLiteral(" · %1").arg(snapshot.currentStep);
        }
        runStatus->setText(progress);
    } else {
        runStatus->setText(runStateText(snapshot.state));
    }
    summaryLabel->setText(QStringLiteral("通过 %1 · 失败 %2 · 跳过 %3")
                              .arg(snapshot.passed)
                              .arg(snapshot.failed)
                              .arg(snapshot.skipped));
    if (snapshot.reportDir.has_value() && !snapshot.reportDir->isEmpty()) {
        m_reportDir = *snapshot.reportDir;
        reportLabel->setText(QStringLiteral("报告：%1").arg(m_reportDir));
        openReportButton->setEnabled(true);
    }
    if (snapshot.droppedResults != 0 || snapshot.droppedEvents != 0) {
        showError(QStringLiteral("界面丢弃了 %1 条结果、%2 条串口事件（报告文件仍完整）")
                      .arg(snapshot.droppedResults)
                      .arg(snapshot.droppedEvents));
    } else if (snapshot.error.has_value() && !snapshot.error->isEmpty()) {
        showError(*snapshot.error);
    } else {
        showError(QString());
    }
}

void AutotestPane::applyResult(const StepResult &result)
{
    while (resultTable->rowCount() >= MAX_TABLE_ROWS) {
        resultTable->removeRow(0);
    }
    const int row = resultTable->rowCount();
    resultTable->insertRow(row);
    const QString stepText = result.path.isEmpty()
        ? QStringLiteral("%1. %2").arg(result.index + 1).arg(result.name)
        : QStringLiteral("%1. %2").arg(result.path, result.name);
    const QStringList values = {
        QString::number(result.iteration),
        stepText,
        verdictText(result.verdict),
        QStringLiteral("%1 ms").arg(result.elapsedMs),
        preview(result.sent),
        preview(result.received),
        result.error,
    };
    for (int column = 0; column < values.size(); ++column) {
        auto *item = new QTableWidgetItem(values.at(column));
        if (column == 2) {
            QColor color;
            if (result.verdict == Verdict::Pass) {
                color = QColor(QStringLiteral("#1a7f37"));
            } else if (result.verdict == Verdict::Fail) {
                color = QColor(QStringLiteral("#cf222e"));
            } else {
                color = QColor(QStringLiteral("#6e7781"));
            }
            item->setForeground(QBrush(color));
        }
        item->setToolTip(values.at(column));
        resultTable->setItem(row, column, item);
    }
    resultTable->scrollToBottom();
}

void AutotestPane::applyTranscript(const TranscriptEntry &entry)
{
    const QString stamp = QDateTime::fromMSecsSinceEpoch(entry.wallNs / 1000000LL)
                              .toString(QStringLiteral("HH:mm:ss.zzz"));
    QString text;
    if (entry.direction == SerialDirection::Sys) {
        text = safeDecode(entry.data, QStringLiteral("utf-8"));
    } else {
        text = QStringLiteral("%1 | %2")
                   .arg(formatHex(entry.data.left(64)),
                        repr(safeDecode(entry.data, QStringLiteral("utf-8"))));
    }
    QString line = QStringLiteral("[%1] %2 %3")
                       .arg(stamp, serialDirectionText(entry.direction), text);
    if (line.size() > MAX_TRANSCRIPT_CHARS) {
        line = line.left(MAX_TRANSCRIPT_CHARS) + QStringLiteral("…");
    }
    transcriptView->appendPlainText(line);
}

void AutotestPane::showOverflow(int dropped)
{
    if (dropped > 0) {
        showError(QStringLiteral("界面队列溢出，丢失 %1 条显示事件（报告文件仍完整）")
                      .arg(dropped));
    }
}

void AutotestPane::clearRunView()
{
    resultTable->setRowCount(0);
    transcriptView->clear();
}

void AutotestPane::applyEnabled(RunState state)
{
    const bool active = isActive(state);
    startButton->setEnabled(!active);
    stopButton->setEnabled(active);
    planEdit->setReadOnly(active);
    loadButton->setEnabled(!active);
    saveButton->setEnabled(!active);
    validateButton->setEnabled(!active);
    visualButton->setEnabled(!active);
    sessionCombo->setEnabled(!active);
    openButton->setEnabled(!active);
    detachButton->setEnabled(!active && sessionCombo->count() > 0);
    repeatSpin->setEnabled(!active);
    stopOnFailCheck->setEnabled(!active);
    if (active) {
        runStatus->setText(state == RunState::Stopping ? QStringLiteral("正在停止…")
                                                       : QStringLiteral("正在运行…"));
    }
}

void AutotestPane::showError(const QString &message)
{
    errorLabel->setText(message);
}

} // namespace egt::autotest
