#include <algorithm>
#include "tools/heatmap/HeatmapWidget.h"

#include <QElapsedTimer>
#include <QPainter>

HeatmapWidget::HeatmapWidget(QWidget *parent) : QWidget(parent)
{
    setMinimumHeight(220);
}

QSize HeatmapWidget::frameSize() const
{
    return m_frame.size();
}

void HeatmapWidget::setFrame(const QImage &frame)
{
    m_frame = frame;
    update();
}

void HeatmapWidget::clear()
{
    m_frame = QImage();
    update();
}

void HeatmapWidget::paintEvent(QPaintEvent *)
{
    QElapsedTimer timer;
    timer.start();
    QPainter painter(this);
    painter.fillRect(rect(), QColor("#0d1117"));
    if (m_frame.isNull()) {
        painter.setPen(QColor("#8b949e"));
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("等待帧…"));
        return;
    }
    const int side = std::max(1, std::min(width(), height()) - 24);
    const QRect target((width() - side) / 2, (height() - side) / 2, side, side);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(target, m_frame);
    emit painted(timer.elapsed());
}
