#include "tools/heatmap/HeatmapPane.h"

#include "tools/heatmap/HeatmapWidget.h"

#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

void HeatmapPane::shutdown()
{
    stop();
}

void HeatmapPane::startDemo()
{
    start();
}

HeatmapPane::HeatmapPane(QWidget *parent) : QWidget(parent)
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
    m_startButton = new QPushButton(QStringLiteral("开始"), this);
    m_stopButton = new QPushButton(QStringLiteral("停止"), this);
    m_stopButton->setEnabled(false);
    auto *clearButton = new QPushButton(QStringLiteral("清空"), this);
    m_status = new QLabel(QStringLiteral("未运行"), this);
    m_status->setMinimumWidth(320);

    auto *row = new QHBoxLayout();
    row->addWidget(new QLabel(QStringLiteral("矩阵"), this));
    row->addWidget(m_sizeSpin);
    row->addWidget(m_fpsSpin);
    row->addWidget(m_startButton);
    row->addWidget(m_stopButton);
    row->addWidget(clearButton);
    row->addStretch(1);
    row->addWidget(m_status);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row);
    layout->addWidget(m_grid, 1);

    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_startButton, &QPushButton::clicked, this, &HeatmapPane::start);
    connect(m_stopButton, &QPushButton::clicked, this, &HeatmapPane::stop);
    connect(clearButton, &QPushButton::clicked, m_grid, &HeatmapWidget::clear);
    connect(m_timer, &QTimer::timeout, this, &HeatmapPane::tick);
    connect(m_grid, &HeatmapWidget::painted, this, &HeatmapPane::onPainted);
}

void HeatmapPane::start()
{
    m_clock.restart();
    m_frames = 0;
    m_timer->setInterval(std::max(1, 1000 / m_fpsSpin->value()));
    m_timer->start();
    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(true);
}

void HeatmapPane::stop()
{
    m_timer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_status->setText(QStringLiteral("已停止 · 共 %1 帧").arg(m_frames));
}

void HeatmapPane::tick()
{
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
