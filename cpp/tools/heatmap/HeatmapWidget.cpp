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
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    painter.fillRect(rect(), dark ? QColor("#0d1117") : QColor("#ffffff"));
    if (m_frame.isNull()) {
        painter.setPen(dark ? QColor("#8b949e") : QColor("#57606a"));
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("等待帧…"));
        return;
    }
    // Keep cells square: fit the matrix inside the widget, not a square box.
    const int cell = std::max(1, std::min((width() - 24) / m_frame.width(),
                                           (height() - 24) / m_frame.height()));
    const int targetWidth = m_frame.width() * cell;
    const int targetHeight = m_frame.height() * cell;
    const QRect target((width() - targetWidth) / 2, (height() - targetHeight) / 2,
                       targetWidth, targetHeight);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(target, m_frame);
    emit painted(timer.elapsed());
}
