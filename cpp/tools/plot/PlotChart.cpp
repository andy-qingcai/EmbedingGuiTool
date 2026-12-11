#include "tools/plot/PlotChart.h"

#include "core/SeriesBuffer.h"

#include <QElapsedTimer>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

PlotChart::PlotChart(QWidget *parent) : QWidget(parent)
{
    setMinimumHeight(220);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setTimerType(Qt::PreciseTimer);
    m_refreshTimer->setInterval(16);
    connect(m_refreshTimer, &QTimer::timeout, this, [this]() {
        if (isVisible()) {
            update();
        }
    });
    setSeriesCount(3);
}

PlotChart::~PlotChart()
{
    for (SeriesBuffer *buffer : m_series) {
        delete buffer;
    }
    m_series.clear();
}

int PlotChart::seriesCount() const
{
    return static_cast<int>(m_series.size());
}

void PlotChart::setSeriesCount(int count)
{
    count = std::clamp(count, 1, kMaxSeries);
    while (static_cast<int>(m_series.size()) > count) {
        delete m_series.back();
        m_series.pop_back();
    }
    while (static_cast<int>(m_series.size()) < count) {
        const int index = static_cast<int>(m_series.size());
        m_series.push_back(new SeriesBuffer(1024 * 1024));
        m_bucketCache.emplace_back();
        m_colorIndexes.push_back(index);
        m_visible.push_back(true);
    }
    while (static_cast<int>(m_bucketCache.size()) > count) {
        m_bucketCache.pop_back();
    }
    while (static_cast<int>(m_colorIndexes.size()) > count) {
        m_colorIndexes.pop_back();
    }
    while (static_cast<int>(m_visible.size()) > count) {
        m_visible.pop_back();
    }
    while (m_names.size() > count) {
        m_names.removeLast();
    }
    while (m_names.size() < count) {
        m_names.append(QStringLiteral("曲线 %1").arg(m_names.size() + 1));
    }
    update();
}

QColor PlotChart::paletteColor(int colorIndex)
{
    static const QColor base[] = {
        QColor("#2f81f7"), QColor("#3fb950"), QColor("#d29922"), QColor("#f85149"),
        QColor("#a371f7"), QColor("#39c5cf"), QColor("#db6d28"), QColor("#8b949e"),
    };
    const int count = static_cast<int>(sizeof(base) / sizeof(base[0]));
    if (colorIndex >= 0 && colorIndex < count) {
        return base[colorIndex];
    }
    // Beyond the hand-picked eight, walk the hue circle deterministically.
    const int hue = ((colorIndex - count) * 47 + 15) % 360;
    return QColor::fromHsv(hue, 190, 225);
}

void PlotChart::setSeriesColorIndex(int index, int colorIndex)
{
    if (index < 0 || index >= static_cast<int>(m_series.size()) || colorIndex < 0) {
        return;
    }
    m_colorIndexes[index] = colorIndex;
    update();
}

int PlotChart::seriesColorIndex(int index) const
{
    return index >= 0 && index < static_cast<int>(m_colorIndexes.size())
        ? m_colorIndexes[index]
        : 0;
}

void PlotChart::setSeriesVisible(int index, bool visible)
{
    if (index < 0 || index >= static_cast<int>(m_series.size())) {
        return;
    }
    m_visible[index] = visible;
    update();
}

bool PlotChart::seriesVisible(int index) const
{
    return index >= 0 && index < static_cast<int>(m_visible.size()) && m_visible[index];
}

SeriesBuffer *PlotChart::series(int index)
{
    return index >= 0 && index < static_cast<int>(m_series.size()) ? m_series[index] : nullptr;
}

void PlotChart::setSeriesName(int index, const QString &name)
{
    if (index < 0 || index >= static_cast<int>(m_series.size())) {
        return;
    }
    while (m_names.size() <= index) {
        m_names.append(QStringLiteral("曲线 %1").arg(m_names.size() + 1));
    }
    if (!name.trimmed().isEmpty()) {
        m_names[index] = name.trimmed();
        update();
    }
}

QString PlotChart::seriesName(int index) const
{
    return index >= 0 && index < m_names.size() ? m_names[index]
                                                 : QStringLiteral("曲线 %1").arg(index + 1);
}

QRect PlotChart::plotRect() const
{
    const int plotWidth = std::max(1, width() - 48);
    return QRect(40, 12, plotWidth, std::max(1, height() - 38));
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
    min = std::max(0.0, min);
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

void PlotChart::setRefreshIntervalMs(int intervalMs)
{
    m_refreshTimer->setInterval(std::max(8, intervalMs));
}

int PlotChart::refreshIntervalMs() const
{
    return m_refreshTimer->interval();
}

quint64 PlotChart::bucketRebuildCount() const
{
    return m_bucketRebuilds;
}

namespace {
void clampViewToZero(double *xMin, double *xMax)
{
    if (*xMin < 0) {
        *xMax -= *xMin;
        *xMin = 0;
    }
    if (*xMax <= *xMin) {
        *xMax = *xMin + 1.0;
    }
}
} // namespace

void PlotChart::resetView()
{
    double first = 0;
    double last = 10;
    bool any = false;
    for (int index = 0; index < seriesCount(); ++index) {
        SeriesBuffer *buffer = m_series[index];
        if (!seriesVisible(index) || buffer->size() <= 0) {
            continue;
        }
        if (!any) {
            first = buffer->firstX();
            last = buffer->lastX();
            any = true;
        } else {
            first = std::min(first, buffer->firstX());
            last = std::max(last, buffer->lastX());
        }
    }
    first = std::max(0.0, first);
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

void PlotChart::followLatest()
{
    m_follow = true;
    double last = 0;
    bool any = false;
    for (int index = 0; index < seriesCount(); ++index) {
        SeriesBuffer *buffer = m_series[index];
        if (!seriesVisible(index) || buffer->size() <= 0) {
            continue;
        }
        last = any ? std::max(last, buffer->lastX()) : buffer->lastX();
        any = true;
    }
    if (any) {
        m_xMax = std::max(1.0, last + 0.2);
        m_xMin = std::max(0.0, m_xMax - 10.0);
    } else {
        m_xMin = 0.0;
        m_xMax = 10.0;
    }
    clampViewToZero(&m_xMin, &m_xMax);
    update();
}

void PlotChart::paintEvent(QPaintEvent *)
{
    clampViewToZero(&m_xMin, &m_xMax);
    QElapsedTimer timer;
    timer.start();
    if (m_follow) {
        double last = 0;
        bool any = false;
        for (int index = 0; index < seriesCount(); ++index) {
            SeriesBuffer *buffer = m_series[index];
            if (!seriesVisible(index) || buffer->size() <= 0) {
                continue;
            }
            last = any ? std::max(last, buffer->lastX()) : buffer->lastX();
            any = true;
        }
        if (any) {
            m_xMax = last + 0.2;
            m_xMin = std::max(0.0, m_xMax - 10.0);
        }
    }
    const int width = std::max(1, this->width());
    const QRect plot = plotRect();
    const int plotWidth = plot.width();
    static const std::vector<PlotBucket> kNoBuckets;
    std::vector<const std::vector<PlotBucket> *> buckets;
    buckets.reserve(m_series.size());
    double yMin = 1e300;
    double yMax = -1e300;
    for (int index = 0; index < seriesCount(); ++index) {
        if (!seriesVisible(index)) {
            buckets.push_back(&kNoBuckets);
            continue;
        }
        SeriesBuffer *buffer = m_series[index];
        BucketCache &cache = m_bucketCache[static_cast<size_t>(index)];
        const quint64 revision = buffer->revision();
        if (cache.revision != revision || cache.xMin != m_xMin || cache.xMax != m_xMax
            || cache.pixels != plotWidth) {
            cache.buckets = buffer->minMaxBuckets(m_xMin, m_xMax, plotWidth);
            cache.revision = revision;
            cache.xMin = m_xMin;
            cache.xMax = m_xMax;
            cache.pixels = plotWidth;
            ++m_bucketRebuilds;
        }
        const std::vector<PlotBucket> &folded = cache.buckets;
        for (const PlotBucket &bucket : folded) {
            if (bucket.has) {
                yMin = std::min(yMin, bucket.min);
                yMax = std::max(yMax, bucket.max);
            }
        }
        buckets.push_back(&folded);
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
        const std::vector<PlotBucket> &folded = *buckets[s];
        if (!m_visible[s]) {
            continue;
        }
        painter.setPen(paletteColor(m_colorIndexes[s]));
        QVector<QLineF> lines;
        QVector<QPointF> centers;
        lines.reserve(static_cast<int>(folded.size()));
        centers.reserve(static_cast<int>(folded.size()));
        auto flushCenters = [&painter, &centers]() {
            if (centers.size() >= 2) {
                painter.drawPolyline(centers);
            }
            centers.clear();
        };
        bool breakBeforeNextSample = false;
        for (size_t i = 0; i < folded.size(); ++i) {
            const PlotBucket &bucket = folded[i];
            if (bucket.gapBefore) {
                // A gap bucket may carry no sample; keep the break pending
                // until the first sample after it so the polyline never
                // bridges lost data.
                flushCenters();
                breakBeforeNextSample = true;
            }
            if (!bucket.has) {
                continue;
            }
            if (breakBeforeNextSample) {
                flushCenters();
                breakBeforeNextSample = false;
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
        flushCenters();
    }
    painter.setPen(dark ? QColor("#8b949e") : QColor("#57606a"));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignLeft, QStringLiteral("%1 s").arg(m_xMin, 0, 'f', 2));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignRight, QStringLiteral("%1 s").arg(m_xMax, 0, 'f', 2));
    painter.drawText(QRectF(0, 0, 38, 16), Qt::AlignRight, QString::number(m_yMax, 'f', 2));
    painter.drawText(QRectF(0, plot.bottom() - 16, 38, 16), Qt::AlignRight,
                     QString::number(m_yMin, 'f', 2));
    drawHover(painter, plot, dark);
    emit painted(timer.elapsed(), drawn);
}

void PlotChart::showEvent(QShowEvent *event)
{
    // Fixed-rate repaint: follow-mode scrolling and the hover crosshair stay
    // smooth even when samples arrive slowly (or not at all).
    m_refreshTimer->start();
    QWidget::showEvent(event);
}

void PlotChart::hideEvent(QHideEvent *event)
{
    m_refreshTimer->stop();
    QWidget::hideEvent(event);
}

void PlotChart::enterEvent(QEnterEvent *event)
{
    m_mouseInside = plotRect().contains(event->position().toPoint());
    setCursor(m_mouseInside ? Qt::CrossCursor : Qt::ArrowCursor);
    update();
    QWidget::enterEvent(event);
}

void PlotChart::leaveEvent(QEvent *event)
{
    m_mouseInside = false;
    setCursor(Qt::ArrowCursor);
    emit hovered(-1, 0, 0, false);
    update();
    QWidget::leaveEvent(event);
}

void PlotChart::drawHover(QPainter &painter, const QRect &plot, bool dark)
{
    if (!m_mouseInside || !plot.contains(m_mousePos.toPoint())) {
        return;
    }
    const double mouseX = m_mousePos.x();
    const double mouseY = m_mousePos.y();
    const double dataX = m_xMin + (mouseX - plot.left()) / plot.width() * (m_xMax - m_xMin);
    const double dataY = m_yMax - (mouseY - plot.top()) / plot.height() * (m_yMax - m_yMin);
    const QColor textColor = dark ? QColor("#c9d1d9") : QColor("#24292f");
    QPen crosshair(dark ? QColor("#6e7681") : QColor("#8c959f"));
    crosshair.setStyle(Qt::DashLine);
    painter.setPen(crosshair);
    painter.drawLine(QPointF(mouseX, plot.top()), QPointF(mouseX, plot.bottom()));
    painter.drawLine(QPointF(plot.left(), mouseY), QPointF(plot.right(), mouseY));

    struct Line {
        QString text;
        QColor color;
    };
    QVector<Line> lines;
    lines.append({QStringLiteral("x = %1").arg(dataX, 0, 'f', 4), textColor});
    lines.append({QStringLiteral("y = %1").arg(dataY, 0, 'f', 4), textColor});
    for (int index = 0; index < seriesCount(); ++index) {
        if (!seriesVisible(index)) {
            continue;
        }
        const SeriesValueAtX value = m_series[index]->valueAt(dataX);
        QString text;
        if (!value.has) {
            text = QStringLiteral("—");
        } else if (value.summarized) {
            text = QStringLiteral("%1 … %2（汇总）")
                       .arg(value.min, 0, 'f', 4)
                       .arg(value.max, 0, 'f', 4);
        } else {
            text = QString::number(value.y, 'f', 4);
        }
        lines.append({QStringLiteral("%1: %2").arg(seriesName(index), text),
                      paletteColor(seriesColorIndex(index))});
    }
    const QFontMetrics metrics(painter.font());
    int textWidth = 0;
    for (const Line &line : lines) {
        textWidth = std::max(textWidth, metrics.horizontalAdvance(line.text));
    }
    const int lineHeight = metrics.lineSpacing();
    const int boxWidth = textWidth + 16;
    const int boxHeight = lines.size() * lineHeight + 12;
    int boxLeft = static_cast<int>(mouseX) + 14;
    if (boxLeft + boxWidth > width() - 4) {
        boxLeft = static_cast<int>(mouseX) - boxWidth - 14;
    }
    boxLeft = std::clamp(boxLeft, 4, std::max(4, width() - boxWidth - 4));
    int boxTop = static_cast<int>(mouseY) + 14;
    if (boxTop + boxHeight > height() - 4) {
        boxTop = static_cast<int>(mouseY) - boxHeight - 14;
    }
    boxTop = std::clamp(boxTop, 4, std::max(4, height() - boxHeight - 4));
    const QRect box(boxLeft, boxTop, boxWidth, boxHeight);
    painter.setPen(dark ? QColor("#30363d") : QColor("#d0d7de"));
    painter.setBrush(dark ? QColor(13, 17, 23, 238) : QColor(255, 255, 255, 245));
    painter.drawRoundedRect(box, 4, 4);
    int baseline = box.top() + 6 + metrics.ascent();
    for (const Line &line : lines) {
        painter.setPen(line.color);
        painter.drawText(box.left() + 8, baseline, line.text);
        baseline += lineHeight;
    }
}

void PlotChart::wheelEvent(QWheelEvent *event)
{
    m_follow = false;
    const int horizontal = event->angleDelta().x();
    const int vertical = event->angleDelta().y();
    const int delta = horizontal != 0 ? horizontal : vertical;
    if (delta == 0) {
        event->accept();
        return;
    }
    // Trackpad left swipe = zoom out, right swipe = zoom in. A vertical
    // wheel keeps the same convention (up = in, down = out).
    const double factor = delta > 0 ? 0.8 : 1.25;
    const double mouseX = std::clamp(event->position().x(), 40.0, width() - 8.0);
    const double ratio = (mouseX - 40.0) / std::max(1, plotRect().width());
    const double anchor = m_xMin + ratio * (m_xMax - m_xMin);
    const double newSpan = std::max(0.001, (m_xMax - m_xMin) * factor);
    double xMin = anchor - ratio * newSpan;
    double xMax = xMin + newSpan;
    clampViewToZero(&xMin, &xMax);
    m_xMin = xMin;
    m_xMax = xMax;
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
            const double newSpan = std::max(0.001, (m_xMax - m_xMin) * factor);
            double xMin = anchor - ratio * newSpan;
            double xMax = xMin + newSpan;
            clampViewToZero(&xMin, &xMax);
            m_xMin = xMin;
            m_xMax = xMax;
            update();
            return true;
        }
        if (gesture->gestureType() == Qt::PanNativeGesture) {
            m_follow = false;
            const double span = m_xMax - m_xMin;
            const double shift = -gesture->delta().x() / std::max(1, width() - 48) * span;
            m_xMin += shift;
            m_xMax += shift;
            clampViewToZero(&m_xMin, &m_xMax);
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
    m_mousePos = event->position();
    const bool inside = plotRect().contains(m_mousePos.toPoint());
    if (inside != m_mouseInside) {
        m_mouseInside = inside;
        if (!m_dragging) {
            setCursor(inside ? Qt::CrossCursor : Qt::ArrowCursor);
        }
    }
    // Repaint on every move: the crosshair and tooltip must follow the mouse
    // even when no new samples arrive.
    update();
    if (!m_dragging) {
        emitHoverSignal();
        return;
    }
    const double span = m_dragXMax - m_dragXMin;
    const double shift = (m_dragStart.x() - event->position().x())
        / std::max(1, plotRect().width()) * span;
    m_xMin = m_dragXMin + shift;
    m_xMax = m_dragXMax + shift;
    clampViewToZero(&m_xMin, &m_xMax);
    update();
    emitHoverSignal();
}

void PlotChart::emitHoverSignal()
{
    const QRect plot = plotRect();
    if (!m_mouseInside || !plot.contains(m_mousePos.toPoint())) {
        emit hovered(-1, 0, 0, false);
        return;
    }
    const double dataX =
        m_xMin + (m_mousePos.x() - plot.left()) / plot.width() * (m_xMax - m_xMin);
    const double yRange = std::max(1e-9, m_yMax - m_yMin);
    int nearest = -1;
    double nearestY = 0;
    double nearestDistance = 28.0;
    for (int index = 0; index < seriesCount(); ++index) {
        if (!seriesVisible(index)) {
            continue;
        }
        const SeriesValueAtX value = m_series[index]->valueAt(dataX);
        if (!value.has) {
            continue;
        }
        const double y = value.summarized ? (value.min + value.max) / 2.0 : value.y;
        const double pixelY =
            plot.bottom() - (y - m_yMin) / yRange * plot.height();
        const double distance = std::abs(pixelY - m_mousePos.y());
        if (distance < nearestDistance) {
            nearestDistance = distance;
            nearest = index;
            nearestY = y;
        }
    }
    emit hovered(nearest, dataX, nearestY, true);
}

void PlotChart::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_dragging = false;
        setCursor(m_mouseInside ? Qt::CrossCursor : Qt::ArrowCursor);
    }
}

void PlotChart::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (plotRect().contains(event->position().toPoint())) {
        followLatest();
    }
}
