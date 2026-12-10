#include "tools/plot/PlotPane.h"

#include "core/SeriesBuffer.h"
#include "tools/plot/PlotChart.h"

#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <vector>

void PlotPane::shutdown()
{
    stop();
}

void PlotPane::startDemo()
{
    start();
}

PlotPane::PlotPane(QWidget *parent) : QWidget(parent)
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
    m_startButton = new QPushButton(QStringLiteral("开始"), this);
    m_stopButton = new QPushButton(QStringLiteral("停止"), this);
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
    row->addWidget(m_startButton);
    row->addWidget(m_stopButton);
    row->addWidget(clearButton);
    row->addWidget(resetButton);
    row->addWidget(benchButton);
    row->addStretch(1);
    row->addWidget(m_status);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row);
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
}

void PlotPane::start()
{
    m_chart->setSeriesCount(m_seriesSpin->value());
    m_clock.restart();
    m_lastTickMs = 0;
    m_samplesGenerated = 0;
    m_chart->setFollowLatest(true);
    m_timer->start();
    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(true);
    m_status->setText(QStringLiteral("运行中"));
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
