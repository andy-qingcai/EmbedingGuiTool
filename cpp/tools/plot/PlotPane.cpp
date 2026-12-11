#include "tools/plot/PlotPane.h"

#include "core/SeriesBuffer.h"
#include "core/Settings.h"
#include "platform/RecordHighlighter.h"
#include "tools/plot/PlotChart.h"
#include "tools/plot/application/PlotFileWorker.h"
#include "tools/plot/application/PlotSourceWorker.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QHeaderView>
#include <QIcon>
#include <QPixmap>
#include <QDoubleSpinBox>
#include <QDialogButtonBox>
#include <QTableWidget>
#include <QFormLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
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

PlotPane::PlotPane(egt::IRawSource *serialSource, egt::IRawSource *networkSource,
                   Settings *settings, QWidget *parent)
    : QWidget(parent), m_source(serialSource), m_networkSource(networkSource),
      m_settings(settings)
{
    m_chart = new PlotChart(this);
    m_bridge = new egt::plot::PlotBridge(this);
    connect(m_bridge, &egt::plot::PlotBridge::batchesReady, this,
            &PlotPane::onBatchesReady);
    m_bridge->start();
    m_rateSpin = new QSpinBox(this);
    m_rateSpin->setRange(1000, 500000);
    m_rateSpin->setSingleStep(10000);
    m_rateSpin->setValue(60000);
    m_rateSpin->setSuffix(QStringLiteral(" 点/s/曲线"));
    m_seriesSpin = new QSpinBox(this);
    m_seriesSpin->setRange(1, PlotChart::kMaxSeries);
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
    m_curveSettingsButton = new QPushButton(QStringLiteral("曲线增益…"), this);
    m_curveSettingsButton->setToolTip(QStringLiteral("为每条曲线设置 y = raw × 增益 + 偏移"));
    row->addWidget(m_curveSettingsButton);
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
    m_attachButton->setObjectName(QStringLiteral("plot.attach"));
    m_detachButton = new QPushButton(QStringLiteral("断开"), this);
    m_detachButton->setObjectName(QStringLiteral("plot.detach"));
    m_detachButton->setEnabled(false);
    m_detachAllButton = new QPushButton(QStringLiteral("全部断开"), this);
    m_detachAllButton->setEnabled(false);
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
    sourceRow->addWidget(m_detachAllButton);
    sourceRow->addWidget(m_sourceStatus, 1);
    if (m_source == nullptr && m_networkSource == nullptr) {
        m_sourceCombo->setEnabled(false);
        m_attachButton->setEnabled(false);
        m_sourceStatus->setText(QStringLiteral("数据源：串口与网络服务都不可用"));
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
    m_parseKindCombo->addItem(QStringLiteral("printf 多格式"),
                              static_cast<int>(egt::plot::ParseKind::Printf));
    m_delimiterEdit = new QLineEdit(this);
    m_delimiterEdit->setPlaceholderText(QStringLiteral("留空 = 逗号/空白；或 , ; \\t"));
    m_delimiterEdit->setMaximumWidth(180);
    m_patternEdit = new QPlainTextEdit(this);
    m_patternEdit->setMaximumHeight(64);
    m_patternEdit->setPlaceholderText(
        QStringLiteral("正则，或 printf 多格式（每行一条，可写 label :: 格式 | 字段名）\n"
                       "TEMP :: T=%f,H=%f | time,temp,hum\n"
                       "ACC :: A=%f,%f,%f | time,ax,ay,az"));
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
    connect(m_chart, &PlotChart::hovered, this, &PlotPane::onChartHovered);
    connect(m_seriesSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int count) {
        if (!m_runtimes.isEmpty() && count < m_chart->seriesCount()) {
            m_sourceStatus->setText(QStringLiteral("运行中不能减少曲线槽；请先断开数据源"));
            m_seriesSpin->setValue(m_chart->seriesCount());
            return;
        }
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
    connect(m_curveSettingsButton, &QPushButton::clicked, this,
            &PlotPane::openCurveSettings);
    connect(m_attachButton, &QPushButton::clicked, this, &PlotPane::attachSource);
    connect(m_detachButton, &QPushButton::clicked, this, &PlotPane::detachSource);
    connect(m_detachAllButton, &QPushButton::clicked, this, &PlotPane::detachAllRuntimes);
    connect(m_sourceCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        loadParserForSelection();
    });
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
        m_patternEdit->setPlainText(m_settings->stringValue(QStringLiteral("plot/pattern")));
        egt::plot::ParserSpec fallback;
        fallback.kind = static_cast<egt::plot::ParseKind>(kind);
        fallback.delimiter = m_delimiterEdit->text();
        if (fallback.delimiter == QStringLiteral("\\t")) {
            fallback.delimiter = QStringLiteral("\t");
        }
        fallback.pattern = m_patternEdit->toPlainText();
        QString ignored;
        m_parserRegistry.setDefaultSpec(fallback, &ignored);
    }
    applyStoredTransforms();
    refreshSources();
    loadParserForSelection();
}

egt::plot::ParserSpec PlotPane::editorSpec() const
{
    egt::plot::ParserSpec spec;
    spec.kind = static_cast<egt::plot::ParseKind>(m_parseKindCombo->currentData().toInt());
    spec.delimiter = m_delimiterEdit->text();
    if (spec.delimiter == QStringLiteral("\\t")) {
        spec.delimiter = QStringLiteral("\t");
    }
    spec.pattern = m_patternEdit->toPlainText();
    return spec;
}

void PlotPane::loadParserForSelection()
{
    const QString key = m_sourceCombo->currentData().toString();
    const egt::plot::ParserSpec spec = m_parserRegistry.spec(key);
    const int kindIndex = m_parseKindCombo->findData(static_cast<int>(spec.kind));
    if (kindIndex >= 0) {
        m_parseKindCombo->setCurrentIndex(kindIndex);
    }
    m_delimiterEdit->setText(spec.delimiter == QStringLiteral("\t")
                                 ? QStringLiteral("\\t")
                                 : spec.delimiter);
    m_patternEdit->setPlainText(spec.pattern);
    const QString scope = key.isEmpty()
        ? QStringLiteral("默认（未接入的数据源与文件）")
        : key;
    m_parserStatus->setText(QStringLiteral("%1：%2").arg(scope, spec.describe()));
}

void PlotPane::persistParserEditor(const egt::plot::ParserSpec &spec)
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("plot/parserKind"), static_cast<int>(spec.kind));
    m_settings->setValue(QStringLiteral("plot/delimiter"), spec.delimiter);
    m_settings->setValue(QStringLiteral("plot/pattern"), spec.pattern);
}

PlotPane::~PlotPane()
{
    shutdown();
}

void PlotPane::setRecordHighlighter(egt::IRecordHighlighter *highlighter)
{
    m_highlighter = highlighter;
}

void PlotPane::setPauseController(egt::IStreamPauseController *controller)
{
    if (m_pauseController == controller) {
        return;
    }
    if (m_pauseController != nullptr) {
        m_pauseController->removeListener(this);
    }
    m_pauseController = controller;
    if (m_pauseController != nullptr) {
        m_pauseController->addListener(this);
    }
}

void PlotPane::onStreamPaused(const QString &sessionId, bool paused)
{
    const bool plotted = std::any_of(
        m_runtimes.cbegin(), m_runtimes.cend(),
        [&sessionId](const SourceRuntime &runtime) { return runtime.sessionId == sessionId; });
    if (!plotted) {
        return;
    }
    if (paused) {
        if (m_pausedSessions.contains(sessionId)) {
            return;
        }
        if (m_pausedSessions.isEmpty()) {
            m_followBeforePause = m_chart->isFollowingLatest();
            m_chart->setFollowLatest(false);
            m_bridge->clear();
            for (const SourceRuntime &runtime : m_runtimes) {
                if (runtime.worker != nullptr) {
                    QMetaObject::invokeMethod(runtime.worker, "setPaused",
                                              Qt::QueuedConnection, Q_ARG(bool, true));
                }
            }
            m_analysisPaused = true;
            m_sourceStatus->setText(
                QStringLiteral("分析暂停：绘图与串口显示已冻结；串口仍在接收并落盘"));
        }
        m_pausedSessions.insert(sessionId);
        return;
    }
    m_pausedSessions.remove(sessionId);
    if (!m_pausedSessions.isEmpty() || !m_analysisPaused) {
        return;
    }
    // Drop anything that raced with the freeze before accepting new data.
    m_bridge->clear();
    for (const SourceRuntime &runtime : m_runtimes) {
        if (runtime.worker != nullptr) {
            QMetaObject::invokeMethod(runtime.worker, "setPaused", Qt::QueuedConnection,
                                      Q_ARG(bool, false));
        }
    }
    m_analysisPaused = false;
    m_chart->setFollowLatest(m_followBeforePause);
    m_sourceStatus->setText(QStringLiteral("分析恢复：绘图继续接收数据"));
}

void PlotPane::refreshSources()
{
    const QString current = m_sourceCombo->currentData().toString();
    m_sourceCombo->clear();
    auto addSessions = [this](egt::IRawSource *source, const QString &prefix) {
        if (source == nullptr) {
            return;
        }
        for (const egt::SourceSessionInfo &session : source->sourceSessions()) {
            if (session.state != egt::SourceState::Open) {
                continue;
            }
            m_sourceCombo->addItem(QStringLiteral("%1 · %2").arg(session.endpoint, session.id),
                                   prefix + QLatin1Char('|') + session.id);
        }
    };
    addSessions(m_source, QStringLiteral("serial"));
    addSessions(m_networkSource, QStringLiteral("net"));
    if (m_sourceCombo->count() == 0) {
        m_sourceCombo->addItem(QStringLiteral("sim://sensor"), QString());
        m_sourceCombo->addItem(QStringLiteral("sim://binary"), QString());
        m_sourceCombo->addItem(QStringLiteral("sim://matrix"), QString());
        m_sourceCombo->addItem(QStringLiteral("tcp://127.0.0.1:9000"), QString());
        m_sourceCombo->addItem(QStringLiteral("telnet://127.0.0.1:23"), QString());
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
    if (m_source == nullptr || !m_runtimes.isEmpty() || m_demoRetries-- <= 0) {
        return;
    }
    refreshSources();
    for (int index = 0; index < m_sourceCombo->count(); ++index) {
        if (m_sourceCombo->itemText(index).contains(QStringLiteral("sensor"))) {
            m_sourceCombo->setCurrentIndex(index);
            attachSource();
            return;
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
    detachAllRuntimes();
    stopFileLoader();
    m_timer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_chart->setSeriesCount(2);
    m_chart->clear();
    clearTextHighlight();
    m_catalog.clear();
    m_textAnchors.clear();
    m_samplesGenerated = 0;
    m_fileThread = new QThread(this);
    m_fileThread->setObjectName(QStringLiteral("plot-file"));
    m_fileWorker = new egt::plot::PlotFileWorker();
    m_fileWorker->moveToThread(m_fileThread);
    connect(m_fileWorker, &egt::plot::PlotFileWorker::batchReady,
            m_bridge, &egt::plot::PlotBridge::submit, Qt::QueuedConnection);
    connect(m_fileWorker, &egt::plot::PlotFileWorker::finished, this,
            &PlotPane::onFileFinished);
    m_fileThread->start();
    m_sourceStatus->setText(QStringLiteral("正在载入 %1…").arg(path));
    const egt::plot::ParserSpec spec = m_parserRegistry.defaultSpec();
    QMetaObject::invokeMethod(
        m_fileWorker, [worker = m_fileWorker, path, spec]() { worker->load(path, spec); },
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
    if (!m_pendingAttachKey.isEmpty()) {
        // The previous open never attached; do not keep its ownership marker.
        m_ownedKeys.remove(m_pendingAttachKey);
        m_pendingAttachKey.clear();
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
    const QString scheme = QUrl(text).scheme().toLower();
    const bool network = scheme == QStringLiteral("tcp") || scheme == QStringLiteral("telnet")
        || scheme == QStringLiteral("udp");
    egt::IRawSource *target = network ? m_networkSource : m_source;
    if (target == nullptr) {
        m_sourceStatus->setText(QStringLiteral("该数据源不可用"));
        return;
    }
    QString error;
    const QString sessionId = target->openSession(
        egt::SourceOpenRequest{text, 115200, true}, &error);
    if (sessionId.isEmpty()) {
        m_sourceStatus->setText(error);
        return;
    }
    m_pendingAttachKey = QString(network ? QStringLiteral("net|") : QStringLiteral("serial|"))
        + sessionId;
    m_ownedKeys.insert(m_pendingAttachKey);
    m_attachRetries = 30;
    m_sourceStatus->setText(QStringLiteral("正在打开 %1…").arg(text));
    tryAttachPending();
}

void PlotPane::tryAttachPending()
{
    if (m_pendingAttachKey.isEmpty()) {
        return;
    }
    const QStringList parts = m_pendingAttachKey.split(QLatin1Char('|'));
    if (parts.size() != 2) {
        m_pendingAttachKey.clear();
        return;
    }
    egt::IRawSource *source = parts.first() == QStringLiteral("net") ? m_networkSource : m_source;
    if (source == nullptr) {
        m_pendingAttachKey.clear();
        return;
    }
    for (const egt::SourceSessionInfo &session : source->sourceSessions()) {
        if (session.id != parts.at(1)) {
            continue;
        }
        if (session.state == egt::SourceState::Open) {
            refreshSources();
            const int index = m_sourceCombo->findData(m_pendingAttachKey);
            if (index >= 0) {
                m_sourceCombo->setCurrentIndex(index);
            }
            m_pendingAttachKey.clear();
            attachSource();
            return;
        }
        if (session.state == egt::SourceState::Error) {
            m_sourceStatus->setText(session.error);
            m_ownedKeys.remove(m_pendingAttachKey);
            m_pendingAttachKey.clear();
            return;
        }
    }
    if (m_attachRetries-- <= 0) {
        m_sourceStatus->setText(QStringLiteral("等待数据源打开超时"));
        m_ownedKeys.remove(m_pendingAttachKey);
        m_pendingAttachKey.clear();
        return;
    }
    QTimer::singleShot(100, this, &PlotPane::tryAttachPending);
}

void PlotPane::openCurveSettings()
{
    const QList<egt::plot::SeriesMeta> entries = m_catalog.allSlots();
    if (entries.isEmpty()) {
        m_sourceStatus->setText(QStringLiteral("还没有曲线；接入数据源后再设置"));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("曲线显示 / 增益 / 偏移"));
    dialog.resize(720, 60 + entries.size() * 40);
    auto *layout = new QVBoxLayout(&dialog);
    auto *table = new QTableWidget(entries.size(), 5, &dialog);
    table->setHorizontalHeaderLabels({QStringLiteral("曲线"), QStringLiteral("显示"),
                                      QStringLiteral("颜色"), QStringLiteral("乘性增益"),
                                      QStringLiteral("加性偏移")});
    table->verticalHeader()->setVisible(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1; column < 5; ++column) {
        table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    }
    QVector<QCheckBox *> visible;
    QVector<QComboBox *> colors;
    QVector<QDoubleSpinBox *> gains;
    QVector<QDoubleSpinBox *> offsets;
    for (int row = 0; row < entries.size(); ++row) {
        const egt::plot::SeriesMeta meta = entries.at(row);
        QString label = m_chart->seriesName(meta.slot);
        if (label.isEmpty()) {
            label = meta.name;
        }
        if (!meta.sourceId.isEmpty()) {
            label += QStringLiteral("（%1）").arg(meta.sourceId);
        }
        auto *shown = new QCheckBox(&dialog);
        shown->setChecked(meta.visible);
        auto *color = new QComboBox(&dialog);
        for (int index = 0; index < PlotChart::kMaxSeries; ++index) {
            QPixmap swatch(12, 12);
            swatch.fill(PlotChart::paletteColor(index));
            color->addItem(QIcon(swatch), QString::number(index + 1), index);
        }
        const int colorIndex = color->findData(meta.colorIndex);
        if (colorIndex >= 0) {
            color->setCurrentIndex(colorIndex);
        }
        auto *gain = new QDoubleSpinBox(&dialog);
        gain->setRange(-1000.0, 1000.0);
        gain->setDecimals(6);
        gain->setSingleStep(0.1);
        gain->setValue(meta.gain);
        auto *offset = new QDoubleSpinBox(&dialog);
        offset->setRange(-1e9, 1e9);
        offset->setDecimals(6);
        offset->setValue(meta.offset);
        table->setItem(row, 0, new QTableWidgetItem(label));
        table->setCellWidget(row, 1, shown);
        table->setCellWidget(row, 2, color);
        table->setCellWidget(row, 3, gain);
        table->setCellWidget(row, 4, offset);
        visible.append(shown);
        colors.append(color);
        gains.append(gain);
        offsets.append(offset);
    }
    layout->addWidget(table, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                         &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    for (int row = 0; row < entries.size(); ++row) {
        const int slot = entries.at(row).slot;
        const int colorIndex = colors[row]->currentData().toInt();
        const double gain = gains[row]->value();
        const double offset = offsets[row]->value();
        m_catalog.setVisible(slot, visible[row]->isChecked());
        m_catalog.setColorIndex(slot, colorIndex);
        m_catalog.setTransform(slot, gain, offset);
        m_chart->setSeriesVisible(slot, visible[row]->isChecked());
        m_chart->setSeriesColorIndex(slot, colorIndex);
        if (SeriesBuffer *buffer = m_chart->series(slot)) {
            buffer->setTransform(gain, offset);
        }
        if (m_settings != nullptr) {
            m_settings->setValue(QStringLiteral("plot/gain/%1").arg(slot),
                                 QString::number(gain, 'g', 12));
            m_settings->setValue(QStringLiteral("plot/offset/%1").arg(slot),
                                 QString::number(offset, 'g', 12));
        }
    }
    m_chart->update();
}

void PlotPane::applyStoredTransforms()
{
    if (m_settings == nullptr) {
        return;
    }
    for (const egt::plot::SeriesMeta &meta : m_catalog.allSlots()) {
        const double gain = m_settings->stringValue(
            QStringLiteral("plot/gain/%1").arg(meta.slot), QStringLiteral("1")).toDouble();
        const double offset = m_settings->stringValue(
            QStringLiteral("plot/offset/%1").arg(meta.slot), QStringLiteral("0")).toDouble();
        m_catalog.setTransform(meta.slot, gain, offset);
        if (SeriesBuffer *buffer = m_chart->series(meta.slot)) {
            buffer->setTransform(gain, offset);
        }
    }
}

void PlotPane::applyParser()
{
    const egt::plot::ParserSpec spec = editorSpec();
    const QString key = m_sourceCombo->currentData().toString();
    QString error;
    const bool stored = key.isEmpty()
        ? m_parserRegistry.setDefaultSpec(spec, &error)
        : m_parserRegistry.setSpec(key, spec, &error);
    if (!stored) {
        m_parserStatus->setText(error);
        return;
    }
    persistParserEditor(spec);
    bool live = false;
    for (const SourceRuntime &runtime : m_runtimes) {
        if (!key.isEmpty() && runtime.key != key) {
            continue;
        }
        live = true;
        if (runtime.worker != nullptr) {
            QMetaObject::invokeMethod(
                runtime.worker, [worker = runtime.worker, spec]() { worker->setSpec(spec); },
                Qt::QueuedConnection);
        }
    }
    if (live) {
        // Local series indices restart with the new parser. Keeping the old
        // global mapping would append unrelated values to an existing curve,
        // so drop the plotted points and let every live source map again.
        clearTextHighlight();
        m_chart->clear();
        m_catalog.clear();
        m_textAnchors.clear();
        m_samplesGenerated = 0;
    }
    const QString scope = key.isEmpty() ? QStringLiteral("默认") : key;
    m_parserStatus->setText(QStringLiteral("%1：%2").arg(scope, spec.describe()));
    m_sourceStatus->setText(
        live
            ? QStringLiteral("解析方式已应用到 %1；已有曲线已清空").arg(scope)
            : QStringLiteral("解析方式已保存到 %1；接入后生效").arg(scope));
}

bool PlotPane::hasRuntime(const QString &key) const
{
    return std::any_of(m_runtimes.cbegin(), m_runtimes.cend(),
                       [&key](const SourceRuntime &runtime) {
                           return runtime.key == key;
                       });
}

void PlotPane::detachRuntime(const QString &key)
{
    int closedSessions = 0;
    for (int index = m_runtimes.size() - 1; index >= 0; --index) {
        SourceRuntime runtime = m_runtimes.at(index);
        if (!key.isEmpty() && runtime.key != key) {
            continue;
        }
        if (m_highlightedSession == runtime.sessionId) {
            clearTextHighlight();
        }
        if (runtime.worker != nullptr) {
            QMetaObject::invokeMethod(runtime.worker, "stop", Qt::BlockingQueuedConnection);
            runtime.worker->detach();
        }
        if (runtime.thread != nullptr) {
            runtime.thread->quit();
            runtime.thread->wait(3000);
        }
        // The worker has stopped, so flushing now cannot race with new
        // submissions; the flush also keeps other sources' queued data.
        if (m_bridge != nullptr && m_bridge->isRunning()) {
            m_bridge->stop();
            m_bridge->start();
        }
        delete runtime.worker;
        delete runtime.thread;
        if (runtime.owned && runtime.source != nullptr) {
            // The pane opened this session; detaching must also release the
            // port/connection instead of leaving it open in the background.
            runtime.source->closeSession(runtime.sessionId);
            m_ownedKeys.remove(runtime.key);
            ++closedSessions;
        }
        m_textAnchors.remove(runtime.sessionId);
        m_pausedSessions.remove(runtime.sessionId);
        m_runtimes.removeAt(index);
        if (m_pausedSessions.isEmpty() && m_analysisPaused) {
            m_analysisPaused = false;
            m_chart->setFollowLatest(m_followBeforePause);
            for (const SourceRuntime &remaining : m_runtimes) {
                if (remaining.worker != nullptr) {
                    QMetaObject::invokeMethod(remaining.worker, "setPaused",
                                              Qt::QueuedConnection, Q_ARG(bool, false));
                }
            }
        }
        // Detaching is an explicit release: clear the source's points and
        // return its slots so the next source can reuse them.
        const QList<egt::plot::SeriesMeta> entries =
            m_catalog.slotsForSource(runtime.sessionId);
        for (const egt::plot::SeriesMeta &meta : entries) {
            if (SeriesBuffer *buffer = m_chart->series(meta.slot)) {
                buffer->clear();
            }
            m_chart->setSeriesVisible(meta.slot, true);
            m_catalog.removeSlot(meta.slot);
        }
    }
    m_attachButton->setEnabled(m_source != nullptr || m_networkSource != nullptr);
    m_detachButton->setEnabled(!m_runtimes.isEmpty());
    m_detachAllButton->setEnabled(!m_runtimes.isEmpty());
    if (closedSessions > 0) {
        m_sourceStatus->setText(
            QStringLiteral("已断开并关闭 %1 个自打开的会话；剩余 %2 个数据源")
                .arg(closedSessions)
                .arg(m_runtimes.size()));
    } else {
        m_sourceStatus->setText(QStringLiteral("已接入 %1 个数据源").arg(m_runtimes.size()));
    }
}

void PlotPane::detachAllRuntimes()
{
    detachRuntime(QString());
}

void PlotPane::attachSource()
{
    const QString key = m_sourceCombo->currentData().toString();
    if (key.isEmpty()) {
        m_sourceStatus->setText(QStringLiteral("请先打开一个数据源"));
        return;
    }
    if (hasRuntime(key)) {
        m_sourceStatus->setText(QStringLiteral("该会话已经接入"));
        return;
    }
    const bool firstSource = m_runtimes.isEmpty();
    if (firstSource) {
        clearTextHighlight();
        m_catalog.clear();
        m_textAnchors.clear();
        m_timer->stop();
        m_startButton->setEnabled(true);
        m_stopButton->setEnabled(false);
        m_chart->setSeriesCount(2);
        m_chart->clear();
        m_samplesGenerated = 0;
        m_chart->setFollowLatest(true);
    }

    const QStringList parts = key.split(QLatin1Char('|'));
    if (parts.size() != 2) {
        return;
    }
    egt::IRawSource *source = parts.first() == QStringLiteral("net") ? m_networkSource : m_source;
    if (source == nullptr) {
        return;
    }
    SourceRuntime runtime;
    runtime.key = key;
    runtime.sessionId = parts.at(1);
    runtime.source = source;
    runtime.owned = m_ownedKeys.contains(key);
    runtime.thread = new QThread(this);
    runtime.thread->setObjectName(QStringLiteral("plot-source"));
    runtime.worker = new egt::plot::PlotSourceWorker(source, runtime.sessionId);
    runtime.worker->moveToThread(runtime.thread);
    connect(runtime.worker, &egt::plot::PlotSourceWorker::batchReady,
            m_bridge, &egt::plot::PlotBridge::submit, Qt::QueuedConnection);
    connect(runtime.worker, &egt::plot::PlotSourceWorker::sourceStatus, this,
            [this, key = key](quint64 chunks, quint64 points, quint64 droppedBytes,
                              int queuedBytes) {
                onSourceStatusFor(key, chunks, points, droppedBytes, queuedBytes);
            });
    runtime.thread->start();
    runtime.worker->attach();
    const egt::plot::ParserSpec spec = m_parserRegistry.spec(key);
    QMetaObject::invokeMethod(
        runtime.worker,
        [worker = runtime.worker, spec]() { worker->setSpec(spec); },
        Qt::QueuedConnection);
    QMetaObject::invokeMethod(runtime.worker, "start", Qt::QueuedConnection);
    m_runtimes.append(runtime);
    if (m_pauseController != nullptr && m_pauseController->isPaused(runtime.sessionId)) {
        onStreamPaused(runtime.sessionId, true);
    }
    m_attachButton->setEnabled(true);
    m_detachButton->setEnabled(true);
    m_detachAllButton->setEnabled(true);
    m_sourceStatus->setText(QStringLiteral("已接入 %1 个数据源").arg(m_runtimes.size()));
}

void PlotPane::detachSource()
{
    detachRuntime(m_sourceCombo->currentData().toString());
}
void PlotPane::clearTextHighlight()
{
    if (m_highlighter != nullptr && !m_highlightedSession.isEmpty()) {
        m_highlighter->clearHighlight(m_highlightedSession);
    }
    m_highlightedSession.clear();
    m_lastHighlightNs = 0;
}

void PlotPane::onChartHovered(int series, double x, double y, bool inside)
{
    Q_UNUSED(y);
    if (!inside || series < 0 || m_highlighter == nullptr) {
        clearTextHighlight();
        return;
    }
    const egt::plot::SeriesMeta meta = m_catalog.meta(series);
    if (meta.sourceId.isEmpty()) {
        clearTextHighlight();
        return;
    }
    const auto found = m_textAnchors.constFind(meta.sourceId);
    if (found == m_textAnchors.constEnd() || found->empty()) {
        clearTextHighlight();
        return;
    }
    const std::deque<egt::plot::TextAnchor> &anchors = found.value();
    auto at = std::lower_bound(anchors.cbegin(), anchors.cend(), x,
                               [](const egt::plot::TextAnchor &anchor, double value) {
                                   return anchor.x < value;
                               });
    if (at == anchors.cend()) {
        --at;
    } else if (at != anchors.cbegin()) {
        const auto previous = at - 1;
        if (x - previous->x <= at->x - x) {
            at = previous;
        }
    }
    if (m_highlightedSession == meta.sourceId && m_lastHighlightNs == at->timestampNs) {
        return;
    }
    if (m_highlightedSession == meta.sourceId && m_highlightClock.isValid()
        && m_highlightClock.elapsed() < 30) {
        return; // one selection per frame is enough while the mouse sweeps
    }
    if (!m_highlightedSession.isEmpty() && m_highlightedSession != meta.sourceId) {
        m_highlighter->clearHighlight(m_highlightedSession);
    }
    if (m_highlighter->highlightAt(meta.sourceId, at->timestampNs)) {
        m_highlightedSession = meta.sourceId;
        m_lastHighlightNs = at->timestampNs;
        m_highlightClock.restart();
    }
}

void PlotPane::onBatchesReady(const QList<egt::plot::SeriesBatch> &batches,
                              int droppedSinceLast)
{
    if (droppedSinceLast > 0) {
        m_bridgeDropped += static_cast<quint64>(droppedSinceLast);
        m_sourceStatus->setText(
            QStringLiteral("显示端处理不过来，已丢弃 %1 批（累计 %2）；曲线已标记空洞")
                .arg(droppedSinceLast)
                .arg(m_bridgeDropped));
    }
    onBatches(batches);
}

void PlotPane::onBatches(const QList<egt::plot::SeriesBatch> &batches)
{
    if (m_analysisPaused) {
        return;
    }
    struct Mapped {
        int chartSeries = 0;
        QString name;
        QList<egt::plot::Sample> samples;
        bool gap = false;
    };
    QList<Mapped> mapped;
    int highest = m_chart->seriesCount() - 1;
    bool full = false;
    constexpr int kMaxTextAnchors = 200000;
    for (const egt::plot::SeriesBatch &batch : batches) {
        if (!batch.anchors.isEmpty()) {
            std::deque<egt::plot::TextAnchor> &anchors = m_textAnchors[batch.sourceId];
            for (const egt::plot::TextAnchor &anchor : batch.anchors) {
                anchors.push_back(anchor);
            }
            while (static_cast<int>(anchors.size()) > kMaxTextAnchors) {
                anchors.pop_front();
            }
        }
        const bool existed = m_catalog.contains(batch.sourceId, batch.series);
        const int slot = m_catalog.slotFor(batch.sourceId, batch.series, batch.name);
        if (slot == egt::plot::SeriesCatalog::kInvalidSlot) {
            full = true;
            continue;
        }
        if (!existed) {
            // First sighting of this series: restore the user's per-slot
            // display settings before showing its first samples.
            const double gain = m_settings != nullptr
                ? m_settings->stringValue(QStringLiteral("plot/gain/%1").arg(slot),
                                          QStringLiteral("1")).toDouble()
                : 1.0;
            const double offset = m_settings != nullptr
                ? m_settings->stringValue(QStringLiteral("plot/offset/%1").arg(slot),
                                          QStringLiteral("0")).toDouble()
                : 0.0;
            m_catalog.setTransform(slot, gain, offset);
            m_catalog.setColorIndex(slot, slot);
        }
        QString name = m_catalog.meta(slot).name;
        if (name.isEmpty()) {
            name = batch.name;
        }
        if (m_runtimes.size() > 1 && !batch.sourceId.isEmpty() && !name.isEmpty()) {
            name = batch.sourceId + QLatin1Char('.') + name;
        }
        mapped.append({slot, name, batch.samples, batch.gap});
        highest = std::max(highest, slot);
    }
    if (highest + 1 > m_chart->seriesCount()) {
        m_chart->setSeriesCount(std::min(PlotChart::kMaxSeries, highest + 1));
    }
    for (const Mapped &batch : mapped) {
        const egt::plot::SeriesMeta meta = m_catalog.meta(batch.chartSeries);
        m_chart->setSeriesName(batch.chartSeries, batch.name);
        m_chart->setSeriesColorIndex(batch.chartSeries, meta.colorIndex);
        m_chart->setSeriesVisible(batch.chartSeries, meta.visible);
        SeriesBuffer *buffer = m_chart->series(batch.chartSeries);
        if (buffer == nullptr) {
            continue;
        }
        buffer->setTransform(meta.gain, meta.offset);
        if (batch.gap) {
            buffer->appendGap();
        }
        std::vector<PlotPoint> points;
        points.reserve(static_cast<size_t>(batch.samples.size()));
        for (const egt::plot::Sample &sample : batch.samples) {
            points.push_back({sample.x, sample.y});
        }
        buffer->append(points.data(), static_cast<qsizetype>(points.size()));
        m_samplesGenerated += static_cast<quint64>(points.size());
    }
    if (full) {
        m_sourceStatus->setText(
            QStringLiteral("曲线槽已满（%1）；部分序列未显示").arg(PlotChart::kMaxSeries));
    }
    m_chart->update();
}

void PlotPane::onSourceStatusFor(const QString &sessionId, quint64 chunks, quint64 points,
                                 quint64 droppedBytes, int queuedBytes)
{
    Q_UNUSED(sessionId);
    if (!m_runtimes.isEmpty() && m_runtimes.first().worker == nullptr) {
        return;
    }
    QString text = QStringLiteral("源：%1 块 · %2 点 · 队列 %3 B · 丢弃 %4 B")
                       .arg(chunks)
                       .arg(points)
                       .arg(queuedBytes)
                       .arg(droppedBytes);
    if (m_bridgeDropped > 0) {
        text += QStringLiteral(" · 显示端丢 %1 批").arg(m_bridgeDropped);
    }
    m_sourceStatus->setText(text);
    if (m_runtimes.size() > 0) {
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
    clearTextHighlight();
    m_chart->clear();
    m_catalog.clear();
    m_textAnchors.clear();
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
    if (m_shutdownDone) {
        return;
    }
    m_shutdownDone = true;
    setPauseController(nullptr);
    m_timer->stop();
    detachAllRuntimes();
    stopFileLoader();
    if (m_bridge != nullptr) {
        m_bridge->stop();
    }
    if (m_networkSource != nullptr) {
        m_networkSource->shutdown();
    }
}
