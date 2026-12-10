#include "tools/plot/PlotPane.h"

#include "core/SeriesBuffer.h"
#include "core/Settings.h"
#include "tools/plot/PlotChart.h"
#include "tools/plot/application/PlotFileWorker.h"
#include "tools/plot/application/PlotSourceWorker.h"

#include <QComboBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QFileDialog>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <vector>

PlotPane::PlotPane(egt::IRawSource *source, Settings *settings, QWidget *parent)
    : QWidget(parent), m_source(source), m_settings(settings)
{
    m_chart = new PlotChart(this);
    m_rateSpin = new QSpinBox(this);
    m_rateSpin->setRange(1000, 500000);
    m_rateSpin->setSingleStep(10000);
    m_rateSpin->setValue(60000);
    m_rateSpin->setSuffix(QStringLiteral(" 点/s/曲线"));
    m_seriesSpin = new QSpinBox(this);
    m_seriesSpin->setRange(1, 8);
    m_seriesSpin->setValue(3);
    m_refreshCombo = new QComboBox(this);
    m_refreshCombo->addItem(QStringLiteral("60 Hz"), 60);
    m_refreshCombo->addItem(QStringLiteral("30 Hz"), 30);
    m_refreshCombo->setToolTip(QStringLiteral("绘图刷新率；与数据到达频率解耦，慢数据也能平滑跟手"));
    m_startButton = new QPushButton(QStringLiteral("合成数据"), this);
    m_startButton->setToolTip(QStringLiteral("生成用于性能测试的合成正弦曲线；真实数据请用上方数据源接入"));
    m_stopButton = new QPushButton(QStringLiteral("停止合成"), this);
    m_stopButton->setEnabled(false);
    auto *clearButton = new QPushButton(QStringLiteral("清空"), this);
    auto *resetButton = new QPushButton(QStringLiteral("复位视图"), this);
    auto *benchButton = new QPushButton(QStringLiteral("1M 点基准"), this);
    m_status = new QLabel(QStringLiteral("未运行"), this);
    m_status->setMinimumWidth(360);

    auto *row = new QHBoxLayout();
    row->addWidget(new QLabel(QStringLiteral("曲线"), this));
    row->addWidget(m_seriesSpin);
    row->addWidget(m_rateSpin);
    row->addWidget(new QLabel(QStringLiteral("刷新"), this));
    row->addWidget(m_refreshCombo);
    row->addWidget(m_startButton);
    row->addWidget(m_stopButton);
    row->addWidget(clearButton);
    row->addWidget(resetButton);
    row->addWidget(benchButton);
    row->addStretch(1);
    row->addWidget(m_status);

    m_sourceCombo = new QComboBox(this);
    m_sourceCombo->setEditable(true);
    m_sourceCombo->setInsertPolicy(QComboBox::NoInsert);
    m_sourceCombo->setObjectName(QStringLiteral("plot.source"));
    m_sourceCombo->setMinimumWidth(260);
    m_sourceCombo->setToolTip(QStringLiteral("选择已打开的会话，或输入 /dev/...、COM3、sim://sensor 后点“打开串口”"));
    m_refreshButton = new QPushButton(QStringLiteral("刷新会话"), this);
    m_openSerialButton = new QPushButton(QStringLiteral("打开串口"), this);
    m_openSerialButton->setObjectName(QStringLiteral("plot.openSerial"));
    m_fileButton = new QPushButton(QStringLiteral("打开文件…"), this);
    m_attachButton = new QPushButton(QStringLiteral("接入会话"), this);
    m_detachButton = new QPushButton(QStringLiteral("断开"), this);
    m_detachButton->setEnabled(false);
    m_sourceStatus = new QLabel(
        QStringLiteral("数据源：接一条已打开的串口会话，按行解析数值（第 1 列 x，其余列曲线）"),
        this);
    auto *sourceRow = new QHBoxLayout();
    sourceRow->addWidget(new QLabel(QStringLiteral("数据源"), this));
    sourceRow->addWidget(m_sourceCombo, 1);
    sourceRow->addWidget(m_refreshButton);
    sourceRow->addWidget(m_openSerialButton);
    sourceRow->addWidget(m_fileButton);
    sourceRow->addWidget(m_attachButton);
    sourceRow->addWidget(m_detachButton);
    sourceRow->addWidget(m_sourceStatus, 1);
    if (m_source == nullptr) {
        m_sourceCombo->setEnabled(false);
        m_attachButton->setEnabled(false);
        m_sourceStatus->setText(QStringLiteral("数据源：串口服务不可用"));
    }

    m_parseKindCombo = new QComboBox(this);
    m_parseKindCombo->setObjectName(QStringLiteral("plot.parserKind"));
    m_parseKindCombo->addItem(QStringLiteral("自动（key=value / 数值列）"),
                              static_cast<int>(egt::plot::ParseKind::Auto));
    m_parseKindCombo->addItem(QStringLiteral("key=value"),
                              static_cast<int>(egt::plot::ParseKind::KeyValue));
    m_parseKindCombo->addItem(QStringLiteral("分隔符"),
                              static_cast<int>(egt::plot::ParseKind::Delimited));
    m_parseKindCombo->addItem(QStringLiteral("正则命名分组"),
                              static_cast<int>(egt::plot::ParseKind::Regex));
    m_delimiterEdit = new QLineEdit(this);
    m_delimiterEdit->setPlaceholderText(QStringLiteral("留空 = 逗号/空白；或 , ; \\t"));
    m_delimiterEdit->setMaximumWidth(180);
    m_patternEdit = new QLineEdit(this);
    m_patternEdit->setPlaceholderText(QStringLiteral("例如 t=(?<t>[\\d.]+) temp=(?<temp>[\\d.]+)"));
    m_parserApplyButton = new QPushButton(QStringLiteral("应用解析"), this);
    m_parserApplyButton->setObjectName(QStringLiteral("plot.parserApply"));
    m_parserStatus = new QLabel(QStringLiteral("自动解析"), this);
    auto *parserRow = new QHBoxLayout();
    parserRow->addWidget(new QLabel(QStringLiteral("解析方式"), this));
    parserRow->addWidget(m_parseKindCombo);
    parserRow->addWidget(new QLabel(QStringLiteral("分隔符"), this));
    parserRow->addWidget(m_delimiterEdit);
    parserRow->addWidget(new QLabel(QStringLiteral("正则"), this));
    parserRow->addWidget(m_patternEdit, 1);
    parserRow->addWidget(m_parserApplyButton);
    parserRow->addWidget(m_parserStatus);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row);
    layout->addLayout(sourceRow);
    layout->addLayout(parserRow);
    layout->addWidget(m_chart, 1);

    m_timer = new QTimer(this);
    m_timer->setInterval(16);
    connect(m_timer, &QTimer::timeout, this, &PlotPane::tick);
    connect(m_startButton, &QPushButton::clicked, this, &PlotPane::start);
    connect(m_stopButton, &QPushButton::clicked, this, &PlotPane::stop);
    connect(clearButton, &QPushButton::clicked, this, &PlotPane::clear);
    connect(resetButton, &QPushButton::clicked, m_chart, &PlotChart::resetView);
    connect(benchButton, &QPushButton::clicked, this, &PlotPane::benchmark);
    connect(m_chart, &PlotChart::painted, this, &PlotPane::onPainted);
    connect(m_seriesSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int count) {
        m_chart->setSeriesCount(count);
    });
    connect(m_refreshCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        const int hz = m_refreshCombo->currentData().toInt();
        m_chart->setRefreshIntervalMs(1000 / std::max(1, hz));
        if (m_settings != nullptr) {
            m_settings->setValue(QStringLiteral("plot/refreshHz"), hz);
        }
    });
    connect(m_refreshButton, &QPushButton::clicked, this, &PlotPane::refreshSources);
    connect(m_fileButton, &QPushButton::clicked, this, &PlotPane::openFile);
    connect(m_openSerialButton, &QPushButton::clicked, this, &PlotPane::openSerialSource);
    connect(m_parserApplyButton, &QPushButton::clicked, this, &PlotPane::applyParser);
    connect(m_attachButton, &QPushButton::clicked, this, &PlotPane::attachSource);
    connect(m_detachButton, &QPushButton::clicked, this, &PlotPane::detachSource);
    if (m_settings != nullptr) {
        m_seriesSpin->setValue(m_settings->intValue(QStringLiteral("plot/series"), 3));
        m_rateSpin->setValue(m_settings->intValue(QStringLiteral("plot/rate"), 60000));
        const int hz = m_settings->intValue(QStringLiteral("plot/refreshHz"), 60);
        const int hzIndex = m_refreshCombo->findData(hz);
        if (hzIndex >= 0) {
            m_refreshCombo->setCurrentIndex(hzIndex);
        }
        const int kind = m_settings->intValue(QStringLiteral("plot/parserKind"), 0);
        const int kindIndex = m_parseKindCombo->findData(kind);
        if (kindIndex >= 0) {
            m_parseKindCombo->setCurrentIndex(kindIndex);
        }
        m_delimiterEdit->setText(
            m_settings->stringValue(QStringLiteral("plot/delimiter")));
        m_patternEdit->setText(m_settings->stringValue(QStringLiteral("plot/pattern")));
        m_parserSpec.kind = static_cast<egt::plot::ParseKind>(kind);
        m_parserSpec.delimiter = m_delimiterEdit->text();
        m_parserSpec.pattern = m_patternEdit->text();
    }
    refreshSources();
}

PlotPane::~PlotPane()
{
    shutdown();
}

void PlotPane::refreshSources()
{
    const QString current = m_sourceCombo->currentData().toString();
    m_sourceCombo->clear();
    if (m_source == nullptr) {
        return;
    }
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (session.state != egt::SourceState::Open) {
            continue;
        }
        m_sourceCombo->addItem(QStringLiteral("%1 · %2").arg(session.endpoint, session.id),
                               session.id);
    }
    if (m_sourceCombo->count() == 0) {
        m_sourceCombo->addItem(QStringLiteral("sim://sensor"), QString());
        m_sourceCombo->addItem(QStringLiteral("sim://binary"), QString());
        m_sourceCombo->addItem(QStringLiteral("sim://matrix"), QString());
    }
    const int index = m_sourceCombo->findData(current);
    if (index >= 0) {
        m_sourceCombo->setCurrentIndex(index);
    }
}

void PlotPane::startSyntheticDemo()
{
    if (m_timer->isActive()) {
        return;
    }
    m_chart->setSeriesCount(m_seriesSpin->value());
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("plot/series"), m_seriesSpin->value());
        m_settings->setValue(QStringLiteral("plot/rate"), m_rateSpin->value());
    }
    m_clock.restart();
    m_lastTickMs = 0;
    m_samplesGenerated = 0;
    m_chart->setFollowLatest(true);
    m_timer->start();
    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(true);
    m_status->setText(QStringLiteral("运行中（合成数据）"));
}

void PlotPane::start()
{
    startSyntheticDemo();
}

void PlotPane::startDemo()
{
    startSyntheticDemo();
    m_demoRetries = 20;
    QTimer::singleShot(100, this, &PlotPane::tryAttachDemoSource);
}

void PlotPane::tryAttachDemoSource()
{
    if (m_source == nullptr || m_attachedSession.size() > 0 || m_demoRetries-- <= 0) {
        return;
    }
    refreshSources();
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (int index = 0; index < m_sourceCombo->count(); ++index) {
        const QString id = m_sourceCombo->itemData(index).toString();
        if (id.isEmpty()) {
            continue;
        }
        for (const egt::SourceSessionInfo &session : sessions) {
            if (session.id == id && session.endpoint.endsWith(QStringLiteral("sensor"))) {
                m_sourceCombo->setCurrentIndex(index);
                attachSource();
                return;
            }
        }
    }
    QTimer::singleShot(200, this, &PlotPane::tryAttachDemoSource);
}

void PlotPane::openFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开数据文件"), QString(),
        QStringLiteral("文本/日志 (*.log *.txt *.csv);;所有文件 (*)"));
    if (path.isEmpty()) {
        return;
    }
    detachRuntime();
    stopFileLoader();
    m_timer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_chart->setSeriesCount(2);
    m_chart->clear();
    m_samplesGenerated = 0;
    m_fileThread = new QThread(this);
    m_fileThread->setObjectName(QStringLiteral("plot-file"));
    m_fileWorker = new egt::plot::PlotFileWorker();
    m_fileWorker->moveToThread(m_fileThread);
    connect(m_fileWorker, &egt::plot::PlotFileWorker::batchReady, this, &PlotPane::onBatches);
    connect(m_fileWorker, &egt::plot::PlotFileWorker::finished, this,
            &PlotPane::onFileFinished);
    m_fileThread->start();
    m_sourceStatus->setText(QStringLiteral("正在载入 %1…").arg(path));
    QMetaObject::invokeMethod(
        m_fileWorker, [worker = m_fileWorker, path, spec = m_parserSpec]() { worker->load(path, spec); },
        Qt::QueuedConnection);
}

void PlotPane::onFileFinished(bool ok, const QString &message, quint64 lines, quint64 points)
{
    Q_UNUSED(lines);
    Q_UNUSED(points);
    m_sourceStatus->setText(message);
    if (!ok) {
        m_status->setText(message);
    }
    m_chart->resetView();
}

void PlotPane::stopFileLoader()
{
    if (m_fileThread != nullptr) {
        m_fileThread->quit();
        m_fileThread->wait(3000);
    }
    delete m_fileWorker;
    m_fileWorker = nullptr;
    if (m_fileThread != nullptr) {
        delete m_fileThread;
        m_fileThread = nullptr;
    }
}

void PlotPane::openSerialSource()
{
    if (m_source == nullptr) {
        return;
    }
    const int index = m_sourceCombo->currentIndex();
    const QString data = m_sourceCombo->currentData().toString();
    const QString text = m_sourceCombo->currentText().trimmed();
    const bool existing = !data.isEmpty() && index >= 0
        && text == m_sourceCombo->itemText(index);
    if (existing) {
        attachSource();
        return;
    }
    if (text.isEmpty()) {
        m_sourceStatus->setText(QStringLiteral("请输入端点或选择会话"));
        return;
    }
    QString error;
    const QString sessionId = m_source->openSession(
        egt::SourceOpenRequest{text, 115200, true}, &error);
    if (sessionId.isEmpty()) {
        m_sourceStatus->setText(error);
        return;
    }
    m_pendingAttachSession = sessionId;
    m_attachRetries = 30;
    m_sourceStatus->setText(QStringLiteral("正在打开 %1…").arg(text));
    tryAttachPending();
}

void PlotPane::tryAttachPending()
{
    if (m_source == nullptr || m_pendingAttachSession.isEmpty()) {
        return;
    }
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (const egt::SourceSessionInfo &session : sessions) {
        if (session.id != m_pendingAttachSession) {
            continue;
        }
        if (session.state == egt::SourceState::Open) {
            refreshSources();
            const int index = m_sourceCombo->findData(m_pendingAttachSession);
            if (index >= 0) {
                m_sourceCombo->setCurrentIndex(index);
            }
            m_pendingAttachSession.clear();
            attachSource();
            return;
        }
        if (session.state == egt::SourceState::Error) {
            m_sourceStatus->setText(session.error);
            m_pendingAttachSession.clear();
            return;
        }
    }
    if (m_attachRetries-- <= 0) {
        m_sourceStatus->setText(QStringLiteral("等待会话打开超时"));
        m_pendingAttachSession.clear();
        return;
    }
    QTimer::singleShot(100, this, &PlotPane::tryAttachPending);
}

void PlotPane::applyParser()
{
    egt::plot::ParserSpec spec;
    spec.kind = static_cast<egt::plot::ParseKind>(m_parseKindCombo->currentData().toInt());
    spec.delimiter = m_delimiterEdit->text();
    if (spec.delimiter == QStringLiteral("\\t")) {
        spec.delimiter = QStringLiteral("\t");
    }
    spec.pattern = m_patternEdit->text();
    QString error;
    if (!spec.validate(&error)) {
        m_parserStatus->setText(error);
        return;
    }
    m_parserSpec = spec;
    m_parserStatus->setText(QStringLiteral("解析：%1").arg(spec.describe()));
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("plot/parserKind"),
                             static_cast<int>(spec.kind));
        m_settings->setValue(QStringLiteral("plot/delimiter"), spec.delimiter);
        m_settings->setValue(QStringLiteral("plot/pattern"), spec.pattern);
    }
    m_chart->clear();
    m_samplesGenerated = 0;
    if (m_sourceWorker != nullptr) {
        QMetaObject::invokeMethod(
            m_sourceWorker, [worker = m_sourceWorker, spec]() { worker->setSpec(spec); },
            Qt::QueuedConnection);
    }
    m_sourceStatus->setText(QStringLiteral("解析方式已切换为 %1；已有曲线已清空")
                                .arg(spec.describe()));
}

void PlotPane::attachSource()
{
    if (m_source == nullptr) {
        return;
    }
    const QString sessionId = m_sourceCombo->currentData().toString();
    if (sessionId.isEmpty()) {
        m_sourceStatus->setText(QStringLiteral("请先打开一条串口会话"));
        return;
    }
    detachRuntime();
    stopFileLoader();
    m_timer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_chart->setSeriesCount(2);
    m_chart->clear();
    m_chart->setFollowLatest(true);
    m_attachedSession = sessionId;
    m_sourceThread = new QThread(this);
    m_sourceThread->setObjectName(QStringLiteral("plot-source"));
    m_sourceWorker = new egt::plot::PlotSourceWorker(m_source, sessionId);
    m_sourceWorker->moveToThread(m_sourceThread);
    connect(m_sourceWorker, &egt::plot::PlotSourceWorker::batchReady, this, &PlotPane::onBatches);
    connect(m_sourceWorker, &egt::plot::PlotSourceWorker::sourceStatus, this,
            &PlotPane::onSourceStatus);
    m_sourceThread->start();
    m_sourceWorker->attach();
    QMetaObject::invokeMethod(
        m_sourceWorker, [worker = m_sourceWorker, spec = m_parserSpec]() { worker->setSpec(spec); },
        Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_sourceWorker, "start", Qt::QueuedConnection);
    m_attachButton->setEnabled(false);
    m_detachButton->setEnabled(true);
    m_sourceStatus->setText(QStringLiteral("已接入 %1，等待文本数值行…").arg(sessionId));
}

void PlotPane::detachRuntime()
{
    if (m_sourceWorker != nullptr) {
        QMetaObject::invokeMethod(m_sourceWorker, "stop", Qt::BlockingQueuedConnection);
        m_sourceWorker->detach();
    }
    if (m_sourceThread != nullptr) {
        m_sourceThread->quit();
        m_sourceThread->wait(3000);
    }
    delete m_sourceWorker;
    m_sourceWorker = nullptr;
    if (m_sourceThread != nullptr) {
        delete m_sourceThread;
        m_sourceThread = nullptr;
    }
    m_attachedSession.clear();
    m_attachButton->setEnabled(m_source != nullptr);
    m_detachButton->setEnabled(false);
}

void PlotPane::detachSource()
{
    detachRuntime();
    m_sourceStatus->setText(QStringLiteral("已断开数据源"));
}

void PlotPane::onBatches(const QList<egt::plot::SeriesBatch> &batches)
{
    int highest = m_chart->seriesCount() - 1;
    for (const egt::plot::SeriesBatch &batch : batches) {
        highest = std::max(highest, batch.series);
    }
    if (highest + 1 > m_chart->seriesCount()) {
        m_chart->setSeriesCount(std::min(8, highest + 1));
    }
    for (const egt::plot::SeriesBatch &batch : batches) {
        m_chart->setSeriesName(batch.series, batch.name);
        SeriesBuffer *buffer = m_chart->series(batch.series);
        if (buffer == nullptr) {
            continue;
        }
        std::vector<PlotPoint> points;
        points.reserve(static_cast<size_t>(batch.samples.size()));
        for (const egt::plot::Sample &sample : batch.samples) {
            points.push_back({sample.x, sample.y});
        }
        buffer->append(points.data(), static_cast<qsizetype>(points.size()));
        m_samplesGenerated += static_cast<quint64>(points.size());
    }
    m_chart->update();
}

void PlotPane::onSourceStatus(quint64 chunks, quint64 points, quint64 droppedBytes, int queuedBytes)
{
    if (m_sourceWorker == nullptr) {
        return;
    }
    m_sourceStatus->setText(
        QStringLiteral("源：%1 块 · %2 点 · 队列 %3 B · 丢弃 %4 B")
            .arg(chunks)
            .arg(points)
            .arg(queuedBytes)
            .arg(droppedBytes));
    if (!m_attachedSession.isEmpty()) {
        m_status->setText(QStringLiteral("数据源运行中 · %1 点").arg(points));
    }
}

void PlotPane::stop()
{
    m_timer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
}

void PlotPane::clear()
{
    m_chart->clear();
    m_samplesGenerated = 0;
}

void PlotPane::tick()
{
    const qint64 now = m_clock.elapsed();
    if (m_lastTickMs == 0) {
        m_lastTickMs = now;
        return;
    }
    const double dt = static_cast<double>(now - m_lastTickMs) / 1000.0;
    m_lastTickMs = now;
    if (dt <= 0) {
        return;
    }
    const int rate = m_rateSpin->value();
    const int count = std::max(1, static_cast<int>(rate * dt + 0.5));
    const int seriesCount = m_chart->seriesCount();
    const double sampleRate = static_cast<double>(rate);
    const double start = static_cast<double>(m_samplesGenerated) / sampleRate;
    const double step = 1.0 / sampleRate;
    for (int s = 0; s < seriesCount; ++s) {
        SeriesBuffer *buffer = m_chart->series(s);
        if (buffer == nullptr) {
            continue;
        }
        std::vector<PlotPoint> points;
        points.reserve(static_cast<size_t>(count));
        const double frequency = 0.4 + 0.27 * s;
        const double phase = 0.8 * s;
        for (int i = 0; i < count; ++i) {
            const double x = start + i * step;
            const double y = std::sin(6.28318530718 * frequency * x + phase)
                + 0.08 * std::sin(2.1 * x + s);
            points.push_back({x, y});
        }
        buffer->append(points.data(), static_cast<qsizetype>(points.size()));
    }
    m_samplesGenerated += static_cast<quint64>(count);
    m_chart->update();
}

void PlotPane::benchmark()
{
    m_chart->setSeriesCount(m_seriesSpin->value());
    QElapsedTimer timer;
    timer.start();
    const int count = 1000000;
    std::vector<PlotPoint> points;
    points.resize(static_cast<size_t>(count));
    for (int s = 0; s < m_chart->seriesCount(); ++s) {
        SeriesBuffer *buffer = m_chart->series(s);
        if (buffer == nullptr) {
            continue;
        }
        for (int i = 0; i < count; ++i) {
            const double x = static_cast<double>(i) / 1000.0;
            points[static_cast<size_t>(i)] = {
                x, std::sin(0.6 * x + s) + 0.05 * std::sin(3.0 * x + s)};
        }
        buffer->append(points.data(), count);
    }
    m_samplesGenerated = static_cast<quint64>(count);
    m_chart->resetView();
    m_chart->update();
    m_status->setText(
        QStringLiteral("基准：%1 条 × 1,000,000 点，写入 %2 ms")
            .arg(m_chart->seriesCount())
            .arg(timer.elapsed()));
}

void PlotPane::onPainted(qint64 elapsedMs, int buckets)
{
    m_paintMs = elapsedMs;
    m_buckets = buckets;
    if (m_timer->isActive()) {
        m_status->setText(
            QStringLiteral("运行中 · 共 %1 万点 · 绘制 %2 ms · %3 像素桶")
                .arg(m_samplesGenerated / 10000)
                .arg(m_paintMs)
                .arg(m_buckets));
    }
}

void PlotPane::shutdown()
{
    m_timer->stop();
    detachRuntime();
    stopFileLoader();
}
