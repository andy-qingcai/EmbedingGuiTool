#include "tools/heatmap/HeatmapPane.h"

#include "core/Settings.h"
#include "tools/heatmap/HeatmapWidget.h"
#include "tools/heatmap/application/HeatmapFileWorker.h"
#include "tools/heatmap/application/HeatmapSourceWorker.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using egt::heatmap::FrameData;
using egt::heatmap::FrameSpec;

namespace {
constexpr int kMaxStoredFrames = 5000;
constexpr qint64 kMaxStoredBytes = 64LL * 1024 * 1024;

struct Color {
    int r;
    int g;
    int b;
};

Color flameColor(double t)
{
    static const Color stops[] = {{0, 0, 0}, {90, 0, 20}, {180, 20, 0},
                                  {255, 90, 0}, {255, 200, 30}, {255, 255, 240}};
    t = std::clamp(t, 0.0, 1.0);
    const double scaled = t * 5.0;
    const int index = std::min(4, static_cast<int>(scaled));
    const double fraction = scaled - index;
    const Color &a = stops[index];
    const Color &b = stops[index + 1];
    return {static_cast<int>(a.r + (b.r - a.r) * fraction),
            static_cast<int>(a.g + (b.g - a.g) * fraction),
            static_cast<int>(a.b + (b.b - a.b) * fraction)};
}

Color grayColor(double t)
{
    const int value = static_cast<int>(std::clamp(t, 0.0, 1.0) * 255.0);
    return {value, value, value};
}

Color viridisColor(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    const int r = static_cast<int>(68 + 180 * t);
    const int g = static_cast<int>(1 + 220 * std::sqrt(t));
    const int b = static_cast<int>(84 + 80 * (1.0 - t));
    return {std::min(255, r), std::min(255, g), std::min(255, b)};
}
} // namespace

HeatmapPane::HeatmapPane(egt::IRawSource *source, Settings *settings, QWidget *parent)
    : QWidget(parent), m_source(source), m_settings(settings)
{
    m_grid = new HeatmapWidget(this);
    m_sizeSpin = new QSpinBox(this);
    m_sizeSpin->setRange(8, 256);
    m_sizeSpin->setValue(64);
    m_sizeSpin->setSuffix(QStringLiteral(" × N"));
    m_fpsSpin = new QSpinBox(this);
    m_fpsSpin->setRange(1, 240);
    m_fpsSpin->setValue(60);
    m_fpsSpin->setSuffix(QStringLiteral(" fps"));
    m_startButton = new QPushButton(QStringLiteral("合成演示"), this);
    m_stopButton = new QPushButton(QStringLiteral("停止"), this);
    m_stopButton->setEnabled(false);
    auto *clearButton = new QPushButton(QStringLiteral("清空"), this);
    m_status = new QLabel(QStringLiteral("未运行"), this);
    m_status->setMinimumWidth(320);

    auto *demoRow = new QHBoxLayout();
    demoRow->addWidget(new QLabel(QStringLiteral("合成矩阵"), this));
    demoRow->addWidget(m_sizeSpin);
    demoRow->addWidget(m_fpsSpin);
    demoRow->addWidget(m_startButton);
    demoRow->addWidget(m_stopButton);
    demoRow->addWidget(clearButton);
    demoRow->addStretch(1);
    demoRow->addWidget(m_status);

    m_sourceCombo = new QComboBox(this);
    m_sourceCombo->setMinimumWidth(260);
    m_refreshButton = new QPushButton(QStringLiteral("刷新会话"), this);
    m_fileButton = new QPushButton(QStringLiteral("打开文件…"), this);
    m_attachButton = new QPushButton(QStringLiteral("接入会话"), this);
    m_detachButton = new QPushButton(QStringLiteral("断开"), this);
    m_detachButton->setEnabled(false);
    m_sourceStatus = new QLabel(QStringLiteral("数据源：未接入"), this);
    auto *sourceRow = new QHBoxLayout();
    sourceRow->addWidget(new QLabel(QStringLiteral("数据源"), this));
    sourceRow->addWidget(m_sourceCombo, 1);
    sourceRow->addWidget(m_refreshButton);
    sourceRow->addWidget(m_fileButton);
    sourceRow->addWidget(m_attachButton);
    sourceRow->addWidget(m_detachButton);
    sourceRow->addWidget(m_sourceStatus, 1);

    m_headerEdit = new QLineEdit(QStringLiteral("AA 55"), this);
    m_headerEdit->setMaximumWidth(180);
    m_rowsSpin = new QSpinBox(this);
    m_rowsSpin->setRange(1, 256);
    m_rowsSpin->setValue(24);
    m_colsSpin = new QSpinBox(this);
    m_colsSpin->setRange(1, 256);
    m_colsSpin->setValue(32);
    m_formatCombo = new QComboBox(this);
    for (int format = 0; format <= static_cast<int>(egt::heatmap::CellFormat::F32); ++format) {
        m_formatCombo->addItem(egt::heatmap::cellFormatName(
                                   static_cast<egt::heatmap::CellFormat>(format)),
                               format);
    }
    m_endianCombo = new QComboBox(this);
    m_endianCombo->addItem(QStringLiteral("小端"), true);
    m_endianCombo->addItem(QStringLiteral("大端"), false);
    m_offsetSpin = new QSpinBox(this);
    m_offsetSpin->setRange(0, 256);
    m_offsetSpin->setValue(1);
    m_frameLengthSpin = new QSpinBox(this);
    m_frameLengthSpin->setRange(0, 65536);
    m_frameLengthSpin->setValue(772);
    m_frameLengthSpin->setSpecialValueText(QStringLiteral("自动"));
    m_applyButton = new QPushButton(QStringLiteral("应用帧格式"), this);

    auto *specRow = new QHBoxLayout();
    specRow->addWidget(new QLabel(QStringLiteral("帧头"), this));
    specRow->addWidget(m_headerEdit);
    specRow->addWidget(new QLabel(QStringLiteral("行"), this));
    specRow->addWidget(m_rowsSpin);
    specRow->addWidget(new QLabel(QStringLiteral("列"), this));
    specRow->addWidget(m_colsSpin);
    specRow->addWidget(new QLabel(QStringLiteral("格式"), this));
    specRow->addWidget(m_formatCombo);
    specRow->addWidget(m_endianCombo);
    specRow->addWidget(new QLabel(QStringLiteral("偏移"), this));
    specRow->addWidget(m_offsetSpin);
    specRow->addWidget(new QLabel(QStringLiteral("帧长"), this));
    specRow->addWidget(m_frameLengthSpin);
    specRow->addWidget(m_applyButton);
    specRow->addStretch(1);
    if (m_source == nullptr) {
        m_sourceCombo->setEnabled(false);
        m_attachButton->setEnabled(false);
        m_sourceStatus->setText(QStringLiteral("数据源：串口服务不可用"));
    }

    m_playButton = new QPushButton(QStringLiteral("播放"), this);
    m_prevButton = new QPushButton(QStringLiteral("◀"), this);
    m_nextButton = new QPushButton(QStringLiteral("▶"), this);
    m_slider = new QSlider(Qt::Horizontal, this);
    m_slider->setRange(0, 0);
    m_frameLabel = new QLabel(QStringLiteral("第 0 帧 / 共 0 帧"), this);
    m_playFpsSpin = new QSpinBox(this);
    m_playFpsSpin->setRange(1, 120);
    m_playFpsSpin->setValue(10);
    m_playFpsSpin->setSuffix(QStringLiteral(" fps"));
    m_followCheck = new QCheckBox(QStringLiteral("跟随最新"), this);
    m_followCheck->setChecked(true);
    m_colormapCombo = new QComboBox(this);
    for (const QString &name : {QStringLiteral("火焰"), QStringLiteral("灰度"),
                                QStringLiteral("Viridis")}) {
        m_colormapCombo->addItem(name);
    }
    auto *playRow = new QHBoxLayout();
    playRow->addWidget(m_prevButton);
    playRow->addWidget(m_playButton);
    playRow->addWidget(m_nextButton);
    playRow->addWidget(m_slider, 1);
    playRow->addWidget(m_frameLabel);
    playRow->addWidget(m_playFpsSpin);
    playRow->addWidget(m_followCheck);
    playRow->addWidget(new QLabel(QStringLiteral("配色"), this));
    playRow->addWidget(m_colormapCombo);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(demoRow);
    layout->addLayout(sourceRow);
    layout->addLayout(specRow);
    layout->addLayout(playRow);
    layout->addWidget(m_grid, 1);

    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_playTimer = new QTimer(this);

    connect(m_startButton, &QPushButton::clicked, this, &HeatmapPane::start);
    connect(m_stopButton, &QPushButton::clicked, this, &HeatmapPane::stop);
    connect(clearButton, &QPushButton::clicked, this, [this]() {
        m_grid->clear();
        m_frameStore.clear();
        m_storeBytes = 0;
        m_shown = -1;
        updateSlider();
    });
    connect(m_timer, &QTimer::timeout, this, &HeatmapPane::tick);
    connect(m_grid, &HeatmapWidget::painted, this, &HeatmapPane::onPainted);
    connect(m_refreshButton, &QPushButton::clicked, this, &HeatmapPane::refreshSources);
    connect(m_fileButton, &QPushButton::clicked, this, &HeatmapPane::openFile);
    connect(m_attachButton, &QPushButton::clicked, this, &HeatmapPane::attachSource);
    connect(m_detachButton, &QPushButton::clicked, this, &HeatmapPane::detachSource);
    connect(m_applyButton, &QPushButton::clicked, this, &HeatmapPane::applySpec);
    connect(m_slider, &QSlider::valueChanged, this, &HeatmapPane::onSliderMoved);
    connect(m_followCheck, &QCheckBox::toggled, this, &HeatmapPane::onFollowToggled);
    connect(m_playButton, &QPushButton::clicked, this, &HeatmapPane::togglePlayback);
    connect(m_prevButton, &QPushButton::clicked, this, &HeatmapPane::stepBackward);
    connect(m_nextButton, &QPushButton::clicked, this, &HeatmapPane::stepForward);
    connect(m_playTimer, &QTimer::timeout, this, &HeatmapPane::playbackTick);
    connect(m_colormapCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this]() {
                renderCurrent();
                if (m_settings != nullptr) {
                    m_settings->setValue(QStringLiteral("heatmap/colormap"),
                                         m_colormapCombo->currentIndex());
                }
            });
    connect(m_playFpsSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int fps) {
        m_playTimer->setInterval(std::max(1, 1000 / std::max(1, fps)));
    });
    if (m_settings != nullptr) {
        m_fpsSpin->setValue(m_settings->intValue(QStringLiteral("heatmap/fps"), 60));
        m_playFpsSpin->setValue(m_settings->intValue(QStringLiteral("heatmap/playFps"), 10));
        const QString header = m_settings->stringValue(QStringLiteral("heatmap/header"),
                                                        QStringLiteral("AA 55"));
        m_headerEdit->setText(header);
        m_rowsSpin->setValue(m_settings->intValue(QStringLiteral("heatmap/rows"), 24));
        m_colsSpin->setValue(m_settings->intValue(QStringLiteral("heatmap/cols"), 32));
        const int format = m_settings->intValue(QStringLiteral("heatmap/format"), 0);
        const int formatIndex = m_formatCombo->findData(format);
        if (formatIndex >= 0) {
            m_formatCombo->setCurrentIndex(formatIndex);
        }
        m_offsetSpin->setValue(m_settings->intValue(QStringLiteral("heatmap/offset"), 1));
        m_frameLengthSpin->setValue(
            m_settings->intValue(QStringLiteral("heatmap/frameLength"), 772));
        const int colormap = m_settings->intValue(QStringLiteral("heatmap/colormap"), 0);
        if (colormap >= 0 && colormap < m_colormapCombo->count()) {
            m_colormapCombo->setCurrentIndex(colormap);
        }
    }
    refreshSources();
}

HeatmapPane::~HeatmapPane()
{
    shutdown();
}

void HeatmapPane::start()
{
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("heatmap/fps"), m_fpsSpin->value());
    }
    m_clock.restart();
    m_frames = 0;
    m_timer->setInterval(std::max(1, 1000 / m_fpsSpin->value()));
    m_timer->start();
    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(true);
}

void HeatmapPane::startDemo()
{
    start();
    m_demoRetries = 25;
    QTimer::singleShot(100, this, &HeatmapPane::tryAttachDemoSource);
}

void HeatmapPane::tryAttachDemoSource()
{
    if (m_source == nullptr || !m_attachedSession.isEmpty() || m_demoRetries-- <= 0) {
        return;
    }
    refreshSources();
    const QList<egt::SourceSessionInfo> sessions = m_source->sourceSessions();
    for (int index = 0; index < m_sourceCombo->count(); ++index) {
        const QString id = m_sourceCombo->itemData(index).toString();
        for (const egt::SourceSessionInfo &session : sessions) {
            if (session.id == id && session.endpoint.endsWith(QStringLiteral("matrix"))) {
                m_sourceCombo->setCurrentIndex(index);
                attachSource();
                return;
            }
        }
    }
    if (m_demoRetries == 24) {
        QString error;
        m_source->openSession(
            egt::SourceOpenRequest{QStringLiteral("sim://matrix"), 115200, true}, &error);
    }
    QTimer::singleShot(200, this, &HeatmapPane::tryAttachDemoSource);
}

void HeatmapPane::stop()
{
    m_timer->stop();
    m_playTimer->stop();
    m_playing = false;
    m_playButton->setText(QStringLiteral("播放"));
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_status->setText(QStringLiteral("已停止 · 共 %1 帧").arg(m_frames));
}

void HeatmapPane::tick()
{
    if (!m_attachedSession.isEmpty() && !m_frameStore.isEmpty()) {
        return; // a live source owns the widget
    }
    const int size = m_sizeSpin->value();
    const double t = static_cast<double>(m_clock.elapsed()) / 1000.0;
    const int cx = static_cast<int>((0.5 + 0.35 * std::sin(t * 1.3)) * (size - 1));
    const int cy = static_cast<int>((0.5 + 0.35 * std::cos(t * 1.7)) * (size - 1));
    QImage frame(size, size, QImage::Format_RGB888);
    for (int y = 0; y < size; ++y) {
        uchar *line = frame.scanLine(y);
        for (int x = 0; x < size; ++x) {
            const int dx = x - cx;
            const int dy = y - cy;
            const int distance = dx * dx + dy * dy;
            const int value = std::max(0, 255 - distance * 3);
            line[x * 3] = static_cast<uchar>(value);
            line[x * 3 + 1] = static_cast<uchar>(value / 3);
            line[x * 3 + 2] = static_cast<uchar>(value / 8);
        }
    }
    m_grid->setFrame(frame);
    ++m_frames;
}

void HeatmapPane::refreshSources()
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
        m_sourceCombo->addItem(QStringLiteral("（没有已打开的串口会话）"), QString());
    }
    const int index = m_sourceCombo->findData(current);
    if (index >= 0) {
        m_sourceCombo->setCurrentIndex(index);
    }
}

FrameSpec HeatmapPane::specFromFields(QString *error) const
{
    FrameSpec spec;
    QString headerText = m_headerEdit->text();
    headerText.remove(QRegularExpression(QStringLiteral("\\s+")));
    if (!headerText.isEmpty()) {
        if (headerText.size() % 2 != 0
            || headerText.contains(QRegularExpression(QStringLiteral("[^0-9A-Fa-f]")))) {
            if (error != nullptr) {
                *error = QStringLiteral("帧头必须是偶数个十六进制字符");
            }
            return spec;
        }
        spec.header = QByteArray::fromHex(headerText.toLatin1());
    }
    spec.rows = m_rowsSpin->value();
    spec.cols = m_colsSpin->value();
    spec.format = static_cast<egt::heatmap::CellFormat>(m_formatCombo->currentData().toInt());
    spec.littleEndian = m_endianCombo->currentData().toBool();
    spec.cellOffset = m_offsetSpin->value();
    spec.frameLength = m_frameLengthSpin->value();
    if (!spec.validate(error)) {
        return spec;
    }
    return spec;
}

void HeatmapPane::applySpec()
{
    QString error;
    const FrameSpec spec = specFromFields(&error);
    if (!error.isEmpty()) {
        m_status->setText(error);
        return;
    }
    m_spec = spec;
    m_frameStore.clear();
    m_storeBytes = 0;
    m_shown = -1;
    updateSlider();
    m_grid->clear();
    if (m_sourceWorker != nullptr) {
        QMetaObject::invokeMethod(
            m_sourceWorker,
            [worker = m_sourceWorker, spec]() { worker->setSpec(spec); },
            Qt::QueuedConnection);
    }
    m_status->setText(QStringLiteral("帧格式已应用：%1×%2 %3")
                          .arg(spec.rows)
                          .arg(spec.cols)
                          .arg(egt::heatmap::cellFormatName(spec.format)));
    if (m_settings != nullptr) {
        m_settings->setValue(QStringLiteral("heatmap/header"), m_headerEdit->text());
        m_settings->setValue(QStringLiteral("heatmap/rows"), spec.rows);
        m_settings->setValue(QStringLiteral("heatmap/cols"), spec.cols);
        m_settings->setValue(QStringLiteral("heatmap/format"),
                             static_cast<int>(spec.format));
        m_settings->setValue(QStringLiteral("heatmap/offset"), spec.cellOffset);
        m_settings->setValue(QStringLiteral("heatmap/frameLength"), spec.frameLength);
        m_settings->setValue(QStringLiteral("heatmap/fps"), m_fpsSpin->value());
        m_settings->setValue(QStringLiteral("heatmap/playFps"), m_playFpsSpin->value());
        m_settings->setValue(QStringLiteral("heatmap/colormap"),
                             m_colormapCombo->currentIndex());
    }
}

void HeatmapPane::openFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开帧文件"), QString(),
        QStringLiteral("二进制 (*.bin *.dat);;所有文件 (*)"));
    if (path.isEmpty()) {
        return;
    }
    detachRuntime();
    stopFileLoader();
    m_timer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    QString error;
    m_spec = specFromFields(&error);
    if (!error.isEmpty()) {
        m_status->setText(error);
        return;
    }
    m_frameStore.clear();
    m_storeBytes = 0;
    m_shown = -1;
    updateSlider();
    m_fileThread = new QThread(this);
    m_fileThread->setObjectName(QStringLiteral("heatmap-file"));
    m_fileWorker = new egt::heatmap::HeatmapFileWorker();
    m_fileWorker->moveToThread(m_fileThread);
    connect(m_fileWorker, &egt::heatmap::HeatmapFileWorker::framesReady, this,
            [this](const QList<egt::heatmap::FrameData> &frames) {
                for (const auto &frame : frames) {
                    onFrameReady(frame);
                }
            });
    connect(m_fileWorker, &egt::heatmap::HeatmapFileWorker::finished, this,
            &HeatmapPane::onFileFinished);
    m_fileThread->start();
    m_sourceStatus->setText(QStringLiteral("正在载入 %1…").arg(path));
    QMetaObject::invokeMethod(
        m_fileWorker,
        [worker = m_fileWorker, path, spec = m_spec]() { worker->load(path, spec); },
        Qt::QueuedConnection);
}

void HeatmapPane::onFileFinished(bool ok, const QString &message, quint64 frames)
{
    m_sourceStatus->setText(message);
    if (!ok) {
        m_status->setText(message);
    }
    if (frames > 0) {
        m_follow = true;
        m_followCheck->setChecked(true);
        m_shown = m_frameStore.size() - 1;
        renderCurrent();
        updateSlider();
    }
}

void HeatmapPane::stopFileLoader()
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

void HeatmapPane::attachSource()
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
    m_frameStore.clear();
    m_storeBytes = 0;
    m_shown = -1;
    updateSlider();
    m_attachedSession = sessionId;
    m_sourceThread = new QThread(this);
    m_sourceThread->setObjectName(QStringLiteral("heatmap-source"));
    QString error;
    m_spec = specFromFields(&error);
    m_sourceWorker = new egt::heatmap::HeatmapSourceWorker(m_source, sessionId);
    m_sourceWorker->moveToThread(m_sourceThread);
    connect(m_sourceWorker, &egt::heatmap::HeatmapSourceWorker::frameReady, this,
            &HeatmapPane::onFrameReady);
    connect(m_sourceWorker, &egt::heatmap::HeatmapSourceWorker::sourceStatus, this,
            &HeatmapPane::onSourceStatus);
    m_sourceThread->start();
    m_sourceWorker->attach();
    QMetaObject::invokeMethod(
        m_sourceWorker, [worker = m_sourceWorker, spec = m_spec]() {
            worker->setSpec(spec);
            worker->start();
        },
        Qt::QueuedConnection);
    m_attachButton->setEnabled(false);
    m_detachButton->setEnabled(true);
    m_sourceStatus->setText(QStringLiteral("已接入 %1").arg(sessionId));
}

void HeatmapPane::detachRuntime()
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

void HeatmapPane::detachSource()
{
    detachRuntime();
    m_sourceStatus->setText(QStringLiteral("已断开数据源"));
}

void HeatmapPane::onFrameReady(const egt::heatmap::FrameData &frame)
{
    m_timer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_frameStore.append(frame);
    m_storeBytes += frame.cells.size() * static_cast<qint64>(sizeof(double));
    while (m_frameStore.size() > kMaxStoredFrames || m_storeBytes > kMaxStoredBytes) {
        const FrameData removed = m_frameStore.takeFirst();
        m_storeBytes -= removed.cells.size() * static_cast<qint64>(sizeof(double));
        if (m_shown > 0) {
            --m_shown;
        }
    }
    if (m_follow) {
        m_shown = m_frameStore.size() - 1;
        renderCurrent();
    }
    updateSlider();
}

void HeatmapPane::onSourceStatus(quint64 frames, quint64 skippedBytes, quint64 badFrames,
                                 int queuedBytes)
{
    m_sourceStatus->setText(
        QStringLiteral("源：%1 帧 · 跳过 %2 B · 坏帧 %3 · 队列 %4 B")
            .arg(frames)
            .arg(skippedBytes)
            .arg(badFrames)
            .arg(queuedBytes));
    if (!m_attachedSession.isEmpty()) {
        m_status->setText(QStringLiteral("数据源运行中 · %1 帧").arg(frames));
    }
}

void HeatmapPane::renderCurrent()
{
    if (m_shown < 0 || m_shown >= m_frameStore.size()) {
        return;
    }
    const FrameData &frame = m_frameStore[m_shown];
    if (frame.cells.isEmpty() || frame.rows <= 0 || frame.cols <= 0) {
        return;
    }
    double minimum = frame.cells.first();
    double maximum = minimum;
    for (double value : frame.cells) {
        if (std::isfinite(value)) {
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
        }
    }
    const double range = maximum - minimum;
    QImage image(frame.cols, frame.rows, QImage::Format_RGB888);
    const int colormap = m_colormapCombo->currentIndex();
    for (int row = 0; row < frame.rows; ++row) {
        uchar *line = image.scanLine(row);
        for (int col = 0; col < frame.cols; ++col) {
            const double value = frame.cells[row * frame.cols + col];
            const double t = range > 1e-12 ? (value - minimum) / range : 0.0;
            const Color color = colormap == 1 ? grayColor(t)
                : (colormap == 2 ? viridisColor(t) : flameColor(t));
            line[col * 3] = static_cast<uchar>(color.r);
            line[col * 3 + 1] = static_cast<uchar>(color.g);
            line[col * 3 + 2] = static_cast<uchar>(color.b);
        }
    }
    m_grid->setFrame(image);
    m_frameLabel->setText(
        QStringLiteral("第 %1 帧 / 共 %2 帧 · %3×%4 · %5..%6")
            .arg(m_shown)
            .arg(m_frameStore.size())
            .arg(frame.rows)
            .arg(frame.cols)
            .arg(minimum, 0, 'f', 1)
            .arg(maximum, 0, 'f', 1));
}

void HeatmapPane::updateSlider()
{
    m_slider->blockSignals(true);
    m_slider->setRange(0, static_cast<int>(std::max<qsizetype>(0, m_frameStore.size() - 1)));
    m_slider->setValue(std::max(0, m_shown));
    m_slider->blockSignals(false);
    if (m_frameStore.isEmpty()) {
        m_frameLabel->setText(QStringLiteral("第 0 帧 / 共 0 帧"));
    }
}

void HeatmapPane::onSliderMoved(int index)
{
    if (index < 0 || index >= m_frameStore.size()) {
        return;
    }
    m_follow = false;
    m_followCheck->setChecked(false);
    m_shown = index;
    renderCurrent();
}

void HeatmapPane::onFollowToggled(bool follow)
{
    m_follow = follow;
    if (follow && !m_frameStore.isEmpty()) {
        m_shown = m_frameStore.size() - 1;
        renderCurrent();
    }
}

void HeatmapPane::togglePlayback()
{
    if (m_frameStore.isEmpty()) {
        return;
    }
    m_playing = !m_playing;
    if (m_playing) {
        m_follow = false;
        m_followCheck->setChecked(false);
        if (m_shown < 0) {
            m_shown = 0;
        }
        m_playTimer->setInterval(std::max(1, 1000 / m_playFpsSpin->value()));
        m_playTimer->start();
        m_playButton->setText(QStringLiteral("暂停"));
    } else {
        m_playTimer->stop();
        m_playButton->setText(QStringLiteral("播放"));
    }
}

void HeatmapPane::playbackTick()
{
    if (m_shown + 1 >= m_frameStore.size()) {
        m_playTimer->stop();
        m_playing = false;
        m_playButton->setText(QStringLiteral("播放"));
        return;
    }
    ++m_shown;
    renderCurrent();
    updateSlider();
}

void HeatmapPane::stepBackward()
{
    if (m_frameStore.isEmpty()) {
        return;
    }
    m_follow = false;
    m_followCheck->setChecked(false);
    m_shown = std::max(0, m_shown - 1);
    renderCurrent();
    updateSlider();
}

void HeatmapPane::stepForward()
{
    if (m_frameStore.isEmpty()) {
        return;
    }
    m_follow = false;
    m_followCheck->setChecked(false);
    m_shown = std::min(static_cast<int>(m_frameStore.size()) - 1, m_shown + 1);
    renderCurrent();
    updateSlider();
}

void HeatmapPane::onPainted(qint64 elapsedMs)
{
    m_paintMs = elapsedMs;
    if (m_timer->isActive()) {
        m_status->setText(
            QStringLiteral("运行中 · %1 × %1 · %2 帧 · 绘制 %3 ms")
                .arg(m_sizeSpin->value())
                .arg(m_frames)
                .arg(m_paintMs));
    }
}

void HeatmapPane::shutdown()
{
    m_timer->stop();
    m_playTimer->stop();
    detachRuntime();
    stopFileLoader();
}
