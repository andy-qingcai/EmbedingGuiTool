#include "core/SeriesBuffer.h"

#include <algorithm>
#include <limits>

SeriesBuffer::SeriesBuffer(qsizetype capacity)
    : m_points(static_cast<size_t>(std::max<qsizetype>(1, capacity))), m_size(0)
{
}

void SeriesBuffer::append(double x, double y)
{
    const PlotPoint point{x, y};
    append(&point, 1);
}

void SeriesBuffer::append(const PlotPoint *points, qsizetype count)
{
    if (points == nullptr || count <= 0) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    const qsizetype cap = static_cast<qsizetype>(m_points.size());
    if (count >= cap) {
        std::copy(points + count - cap, points + count, m_points.begin());
        m_head = 0;
        m_size = cap;
        m_dropped += static_cast<quint64>(count - cap);
        return;
    }
    const qsizetype free = cap - m_size;
    if (count > free) {
        const qsizetype drop = count - free;
        m_head = (m_head + drop) % cap;
        m_size -= drop;
        m_dropped += static_cast<quint64>(drop);
    }
    const qsizetype tail = (m_head + m_size) % cap;
    const qsizetype first = std::min(count, cap - tail);
    std::copy(points, points + first, m_points.begin() + tail);
    if (first < count) {
        std::copy(points + first, points + count, m_points.begin());
    }
    m_size += count;
}

void SeriesBuffer::clear()
{
    QMutexLocker locker(&m_mutex);
    m_head = 0;
    m_size = 0;
}

qsizetype SeriesBuffer::size() const
{
    QMutexLocker locker(&m_mutex);
    return m_size;
}

qsizetype SeriesBuffer::capacity() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<qsizetype>(m_points.size());
}

quint64 SeriesBuffer::droppedPoints() const
{
    QMutexLocker locker(&m_mutex);
    return m_dropped;
}

bool SeriesBuffer::latest(PlotPoint *out) const
{
    QMutexLocker locker(&m_mutex);
    if (m_size == 0) {
        return false;
    }
    if (out != nullptr) {
        *out = m_points[(m_head + m_size - 1) % m_points.size()];
    }
    return true;
}

double SeriesBuffer::firstX() const
{
    QMutexLocker locker(&m_mutex);
    if (m_size == 0) {
        return 0;
    }
    return m_points[m_head].x;
}

double SeriesBuffer::lastX() const
{
    QMutexLocker locker(&m_mutex);
    if (m_size == 0) {
        return 0;
    }
    return m_points[(m_head + m_size - 1) % m_points.size()].x;
}

std::vector<PlotBucket> SeriesBuffer::minMaxBuckets(
    double xMin, double xMax, int pixels) const
{
    QMutexLocker locker(&m_mutex);
    std::vector<PlotBucket> buckets;
    if (pixels <= 0) {
        return buckets;
    }
    buckets.resize(static_cast<size_t>(pixels));
    if (m_size == 0 || !(xMax > xMin)) {
        return buckets;
    }
    const double scale = (pixels - 1) / (xMax - xMin);
    const qsizetype cap = static_cast<qsizetype>(m_points.size());
    for (qsizetype i = 0; i < m_size; ++i) {
        const PlotPoint &point = m_points[(m_head + i) % cap];
        if (point.x < xMin || point.x > xMax) {
            continue;
        }
        int index = static_cast<int>((point.x - xMin) * scale + 0.5);
        index = std::clamp(index, 0, pixels - 1);
        PlotBucket &bucket = buckets[static_cast<size_t>(index)];
        if (!bucket.has) {
            bucket.min = point.y;
            bucket.max = point.y;
            bucket.has = true;
        } else {
            bucket.min = std::min(bucket.min, point.y);
            bucket.max = std::max(bucket.max, point.y);
        }
    }
    return buckets;
}
