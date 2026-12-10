#include "tools/plot/PlotChart.h"

#include "core/SeriesBuffer.h"

#include <QElapsedTimer>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

PlotChart::PlotChart(QWidget *parent) : QWidget(parent)
{
    setMinimumHeight(220);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    m_colors = {QColor("#2f81f7"), QColor("#3fb950"), QColor("#d29922"), QColor("#f85149"),
                QColor("#a371f7"), QColor("#39c5cf"), QColor("#db6d28"), QColor("#8b949e")};
    setSeriesCount(3);
}

int PlotChart::seriesCount() const
{
    return static_cast<int>(m_series.size());
}

void PlotChart::setSeriesCount(int count)
{
    count = std::clamp(count, 1, static_cast<int>(m_colors.size()));
    while (static_cast<int>(m_series.size()) > count) {
        delete m_series.back();
        m_series.pop_back();
    }
    while (static_cast<int>(m_series.size()) < count) {
        m_series.push_back(new SeriesBuffer(1024 * 1024));
    }
    update();
}

SeriesBuffer *PlotChart::series(int index)
{
    return index >= 0 && index < static_cast<int>(m_series.size()) ? m_series[index] : nullptr;
}

void PlotChart::clear()
{
    for (SeriesBuffer *buffer : m_series) {
        buffer->clear();
    }
    resetView();
}

QRectF PlotChart::xRange() const
{
    return QRectF(m_xMin, m_yMin, m_xMax - m_xMin, m_yMax - m_yMin);
}

void PlotChart::setXRange(double min, double max)
{
    if (max > min) {
        m_xMin = min;
        m_xMax = max;
        update();
    }
}

void PlotChart::setFollowLatest(bool follow)
{
    m_follow = follow;
    update();
}

void PlotChart::resetView()
{
    double first = 0;
    double last = 10;
    bool any = false;
    for (SeriesBuffer *buffer : m_series) {
        if (buffer->size() > 0) {
            if (!any) {
                first = buffer->firstX();
                last = buffer->lastX();
                any = true;
            } else {
                first = std::min(first, buffer->firstX());
                last = std::max(last, buffer->lastX());
            }
        }
    }
    if (!any || !(last > first)) {
        first = 0;
        last = 10;
    }
    m_follow = false;
    m_xMin = first;
    m_xMax = last;
    m_yMin = -1.5;
    m_yMax = 1.5;
    update();
}

void PlotChart::paintEvent(QPaintEvent *)
{
    QElapsedTimer timer;
    timer.start();
    if (m_follow) {
        double last = 0;
        bool any = false;
        for (SeriesBuffer *buffer : m_series) {
            if (buffer->size() > 0) {
                last = any ? std::max(last, buffer->lastX()) : buffer->lastX();
                any = true;
            }
        }
        if (any) {
            m_xMax = last + 0.2;
            m_xMin = std::max(0.0, m_xMax - 10.0);
        }
    }
    const int width = std::max(1, this->width());
    const int plotWidth = std::max(1, width - 48);
    std::vector<std::vector<PlotBucket>> buckets;
    buckets.reserve(m_series.size());
    double yMin = 1e300;
    double yMax = -1e300;
    for (SeriesBuffer *buffer : m_series) {
        std::vector<PlotBucket> folded = buffer->minMaxBuckets(m_xMin, m_xMax, plotWidth);
        for (const PlotBucket &bucket : folded) {
            if (bucket.has) {
                yMin = std::min(yMin, bucket.min);
                yMax = std::max(yMax, bucket.max);
            }
        }
        buckets.push_back(std::move(folded));
    }
    if (yMin > yMax) {
        yMin = -1;
        yMax = 1;
    }
    const double pad = std::max(0.1, (yMax - yMin) * 0.08);
    m_yMin = yMin - pad;
    m_yMax = yMax + pad;
    if (m_yMax - m_yMin < 1e-9) {
        m_yMin -= 1;
        m_yMax += 1;
    }

    QPainter painter(this);
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    painter.fillRect(rect(), dark ? QColor("#0d1117") : QColor("#ffffff"));
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(dark ? QColor("#30363d") : QColor("#d0d7de"));
    const QRect plot(40, 12, plotWidth, std::max(1, height() - 38));
    painter.drawRect(plot);
    painter.setPen(dark ? QColor("#21262d") : QColor("#eaeef2"));
    for (int i = 1; i < 5; ++i) {
        const int x = plot.left() + plot.width() * i / 5;
        painter.drawLine(x, plot.top(), x, plot.bottom());
        const int y = plot.top() + plot.height() * i / 5;
        painter.drawLine(plot.left(), y, plot.right(), y);
    }
    const double yRange = m_yMax - m_yMin;
    int drawn = 0;
    for (size_t s = 0; s < buckets.size(); ++s) {
        const std::vector<PlotBucket> &folded = buckets[s];
        painter.setPen(m_colors[s % m_colors.size()]);
        QVector<QLineF> lines;
        QVector<QPointF> centers;
        lines.reserve(static_cast<int>(folded.size()));
        centers.reserve(static_cast<int>(folded.size()));
        for (size_t i = 0; i < folded.size(); ++i) {
            const PlotBucket &bucket = folded[i];
            if (!bucket.has) {
                continue;
            }
            const double x = plot.left() + static_cast<double>(i) + 0.5;
            const double top = plot.bottom() - (bucket.max - m_yMin) / yRange * plot.height();
            const double bottom = plot.bottom() - (bucket.min - m_yMin) / yRange * plot.height();
            lines.append(QLineF(x, top, x, std::max(bottom, top + 1.0)));
            const double mid = (bucket.min + bucket.max) / 2.0;
            centers.append(QPointF(x, plot.bottom() - (mid - m_yMin) / yRange * plot.height()));
            ++drawn;
        }
        painter.drawLines(lines);
        if (centers.size() >= 2) {
            painter.drawPolyline(centers);
        }
    }
    painter.setPen(dark ? QColor("#8b949e") : QColor("#57606a"));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignLeft, QStringLiteral("%1 s").arg(m_xMin, 0, 'f', 2));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignRight, QStringLiteral("%1 s").arg(m_xMax, 0, 'f', 2));
    painter.drawText(QRectF(0, 0, 38, 16), Qt::AlignRight, QString::number(m_yMax, 'f', 2));
    painter.drawText(QRectF(0, plot.bottom() - 16, 38, 16), Qt::AlignRight,
                     QString::number(m_yMin, 'f', 2));
    emit painted(timer.elapsed(), drawn);
}

void PlotChart::wheelEvent(QWheelEvent *event)
{
    m_follow = false;
    const double factor = event->angleDelta().y() > 0 ? 0.8 : 1.25;
    const double mouseX = std::clamp(event->position().x(), 40.0, width() - 8.0);
    const double ratio = (mouseX - 40.0) / std::max(1, width() - 48);
    const double anchor = m_xMin + ratio * (m_xMax - m_xMin);
    const double newSpan = (m_xMax - m_xMin) * factor;
    m_xMin = anchor - ratio * newSpan;
    m_xMax = m_xMin + newSpan;
    update();
    event->accept();
}

bool PlotChart::event(QEvent *event)
{
    if (event->type() == QEvent::NativeGesture) {
        auto *gesture = static_cast<QNativeGestureEvent *>(event);
        if (gesture->gestureType() == Qt::ZoomNativeGesture) {
            m_follow = false;
            const double mouseX = std::clamp(gesture->position().x(), 40.0, width() - 8.0);
            const double ratio = (mouseX - 40.0) / std::max(1, width() - 48);
            const double anchor = m_xMin + ratio * (m_xMax - m_xMin);
            const double factor = std::clamp(1.0 / (1.0 + gesture->value()), 0.2, 5.0);
            const double newSpan = (m_xMax - m_xMin) * factor;
            m_xMin = anchor - ratio * newSpan;
            m_xMax = m_xMin + newSpan;
            update();
            return true;
        }
        if (gesture->gestureType() == Qt::PanNativeGesture) {
            m_follow = false;
            const double span = m_xMax - m_xMin;
            const double shift = -gesture->delta().x() / std::max(1, width() - 48) * span;
            m_xMin += shift;
            m_xMax += shift;
            update();
            return true;
        }
    }
    return QWidget::event(event);
}

void PlotChart::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_dragging = true;
        m_follow = false;
        m_dragStart = event->position();
        m_dragXMin = m_xMin;
        m_dragXMax = m_xMax;
        setCursor(Qt::ClosedHandCursor);
    }
}

void PlotChart::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_dragging) {
        return;
    }
    const double span = m_dragXMax - m_dragXMin;
    const double shift = (m_dragStart.x() - event->position().x()) / std::max(1, width() - 48) * span;
    m_xMin = m_dragXMin + shift;
    m_xMax = m_dragXMax + shift;
    update();
}

void PlotChart::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_dragging = false;
        unsetCursor();
    }
}

void PlotChart::mouseDoubleClickEvent(QMouseEvent *)
{
    resetView();
}
