#include "tools/imu/presentation/Chart.h"

#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPolygonF>

#include <algorithm>
#include <cmath>

namespace egt::imu::presentation {
namespace {

const QColor kColors[3] = {QColor(0xE5, 0x6B, 0x6B), QColor(0x5C, 0xB8, 0x5C),
                           QColor(0x5B, 0x8D, 0xEF)};
const char *kAxisNames[3] = {"X", "Y", "Z"};

} // namespace

ImuChart::ImuChart(Kind kind, QWidget *parent) : QWidget(parent), m_kind(kind)
{
    setMinimumSize(280, 130);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void ImuChart::setKind(Kind kind)
{
    if (m_kind == kind) {
        return;
    }
    m_kind = kind;
    update();
}

QString ImuChart::unit() const
{
    return m_kind == Kind::Gyro ? QStringLiteral("dps") : QStringLiteral("g");
}

QString ImuChart::title() const
{
    return m_kind == Kind::Gyro ? QStringLiteral("陀螺角速度") : QStringLiteral("加速度");
}

void ImuChart::setSamples(const QList<domain::ImuSample> &samples)
{
    m_samples = samples;
    if (m_samples.size() > m_maxSamples) {
        m_samples = m_samples.mid(m_samples.size() - m_maxSamples);
    }
    update();
}

double ImuChart::valueAt(const domain::ImuSample &sample, int axis) const
{
    return m_kind == Kind::Gyro ? sample.gyroDps(axis) : sample.accelG(axis);
}

void ImuChart::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QColor textColor = palette().color(QPalette::WindowText);
    const QColor gridColor = palette().color(QPalette::Mid);
    const QRectF area = rect().adjusted(46, 22, -8, -8);

    painter.fillRect(rect(), palette().color(QPalette::Base));

    painter.setPen(textColor);
    QFont titleFont = font();
    titleFont.setBold(true);
    painter.setFont(titleFont);
    painter.drawText(QRectF(6, 2, width() - 12, 18), Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral("%1 (%2)").arg(title(), unit()));

    // Legend.
    QFont legendFont = font();
    legendFont.setPointSizeF(std::max(6.0, font().pointSizeF() - 1.0));
    painter.setFont(legendFont);
    int legendX = width() - 96;
    for (int axis = 0; axis < 3; ++axis) {
        painter.setPen(kColors[axis]);
        painter.drawText(QRectF(legendX, 2, 28, 18), Qt::AlignLeft | Qt::AlignVCenter,
                         QString::fromLatin1(kAxisNames[axis]));
        legendX += 30;
    }

    if (m_samples.isEmpty()) {
        painter.setPen(textColor);
        painter.drawText(area, Qt::AlignCenter, QStringLiteral("等待数据…"));
        return;
    }

    const double minimumSpan = m_kind == Kind::Gyro ? 20.0 : 0.2;
    double maxAbs = 0.0;
    for (const domain::ImuSample &sample : m_samples) {
        for (int axis = 0; axis < 3; ++axis) {
            maxAbs = std::max(maxAbs, std::abs(valueAt(sample, axis)));
        }
    }
    const double range = std::max(maxAbs * 1.15, minimumSpan * 0.5);
    if (range <= 0.0) {
        return;
    }

    // Grid and y labels.
    painter.setFont(legendFont);
    for (int line = 0; line <= 4; ++line) {
        const double fraction = line / 4.0;
        const double y = area.top() + fraction * area.height();
        const double value = range - 2.0 * range * fraction;
        painter.setPen(gridColor);
        painter.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        painter.setPen(textColor);
        painter.drawText(QRectF(0, y - 8, area.left() - 4, 16),
                         Qt::AlignRight | Qt::AlignVCenter,
                         QString::number(value, 'f', m_kind == Kind::Gyro ? 0 : 2));
    }

    const int count = static_cast<int>(m_samples.size());
    const int pixels = std::max(1, static_cast<int>(area.width()));
    const int stride = std::max(1, (count + pixels * 2 - 1) / (pixels * 2));

    for (int axis = 0; axis < 3; ++axis) {
        QPolygonF points;
        points.reserve(count / stride + 2);
        for (int i = 0; i < count; i += stride) {
            const double x = area.left() + area.width() * (count == 1 ? 0.0 : double(i) / (count - 1));
            const double normalized = valueAt(m_samples.at(i), axis) / range;
            const double y = area.center().y() - normalized * area.height() * 0.5;
            points.append(QPointF(x, y));
        }
        if (count > 1 && (count - 1) % stride != 0) {
            const double x = area.right();
            const double normalized = valueAt(m_samples.last(), axis) / range;
            points.append(QPointF(x, area.center().y() - normalized * area.height() * 0.5));
        }
        painter.setPen(QPen(kColors[axis], 1.4));
        painter.drawPolyline(points);
    }

    // Zero line on top of the data for orientation.
    painter.setPen(QPen(gridColor, 1.0, Qt::DashLine));
    painter.drawLine(QPointF(area.left(), area.center().y()),
                     QPointF(area.right(), area.center().y()));
}

} // namespace egt::imu::presentation
