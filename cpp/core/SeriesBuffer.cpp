#include "core/SeriesBuffer.h"

#include <algorithm>

namespace {
constexpr qsizetype kBlockPoints = 256;
constexpr qsizetype kMaxBlocks = 8192;
}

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
        // Everything currently held leaves the raw ring, plus the prefix of the
        // new batch that cannot fit; summarize them in x order before copying.
        for (qsizetype i = 0; i < m_size; ++i) {
            foldPoint(m_points[(m_head + i) % cap]);
        }
        const qsizetype prefix = count - cap;
        for (qsizetype i = 0; i < prefix; ++i) {
            foldPoint(points[i]);
        }
        m_summarized += static_cast<quint64>(m_size + prefix);
        std::copy(points + prefix, points + count, m_points.begin());
        m_head = 0;
        m_size = cap;
        return;
    }
    const qsizetype free = cap - m_size;
    if (count > free) {
        const qsizetype evict = count - free;
        for (qsizetype i = 0; i < evict; ++i) {
            foldPoint(m_points[(m_head + i) % cap]);
        }
        m_head = (m_head + evict) % cap;
        m_size -= evict;
        m_summarized += static_cast<quint64>(evict);
    }
    const qsizetype tail = (m_head + m_size) % cap;
    const qsizetype first = std::min(count, cap - tail);
    std::copy(points, points + first, m_points.begin() + tail);
    if (first < count) {
        std::copy(points + first, points + count, m_points.begin());
    }
    m_size += count;
}

void SeriesBuffer::foldPoint(const PlotPoint &point)
{
    if (m_history.empty() || m_history.back().points >= kBlockPoints
        || point.x < m_history.back().x1) {
        m_history.push_back({point.x, point.x, point.y, point.y, 1});
    } else {
        HistoryBlock &block = m_history.back();
        block.x1 = point.x;
        block.min = std::min(block.min, point.y);
        block.max = std::max(block.max, point.y);
        ++block.points;
    }
    mergeHistoryLocked();
}

void SeriesBuffer::mergeHistoryLocked()
{
    while (static_cast<qsizetype>(m_history.size()) > kMaxBlocks) {
        std::deque<HistoryBlock> merged;
        for (size_t i = 0; i < m_history.size(); i += 2) {
            if (i + 1 >= m_history.size()) {
                merged.push_back(m_history[i]);
                break;
            }
            const HistoryBlock &a = m_history[i];
            const HistoryBlock &b = m_history[i + 1];
            merged.push_back({a.x0, b.x1, std::min(a.min, b.min), std::max(a.max, b.max),
                              a.points + b.points});
        }
        m_history.swap(merged);
    }
}

void SeriesBuffer::clear()
{
    QMutexLocker locker(&m_mutex);
    m_head = 0;
    m_size = 0;
    m_history.clear();
    m_summarized = 0;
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

quint64 SeriesBuffer::summarizedPoints() const
{
    QMutexLocker locker(&m_mutex);
    return m_summarized;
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
    if (!m_history.empty()) {
        return m_history.front().x0;
    }
    if (m_size == 0) {
        return 0;
    }
    return m_points[m_head].x;
}

double SeriesBuffer::lastX() const
{
    QMutexLocker locker(&m_mutex);
    if (m_size == 0) {
        if (!m_history.empty()) {
            return m_history.back().x1;
        }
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
    if (!(xMax > xMin)) {
        return buckets;
    }
    const double scale = (pixels - 1) / (xMax - xMin);
    auto note = [&buckets, pixels, xMin, scale](double x, double yMin, double yMax) {
        int index = static_cast<int>((x - xMin) * scale + 0.5);
        index = std::clamp(index, 0, pixels - 1);
        PlotBucket &bucket = buckets[static_cast<size_t>(index)];
        if (!bucket.has) {
            bucket.min = yMin;
            bucket.max = yMax;
            bucket.has = true;
        } else {
            bucket.min = std::min(bucket.min, yMin);
            bucket.max = std::max(bucket.max, yMax);
        }
    };
    for (const HistoryBlock &block : m_history) {
        if (block.x1 < xMin || block.x0 > xMax) {
            continue;
        }
        // A coarse block may span many pixel columns; note both ends and the
        // centre so the envelope does not disappear at old zoom levels.
        note(block.x0, block.min, block.max);
        note(block.x1, block.min, block.max);
        note((block.x0 + block.x1) / 2, block.min, block.max);
    }
    const qsizetype cap = static_cast<qsizetype>(m_points.size());
    for (qsizetype i = 0; i < m_size; ++i) {
        const PlotPoint &point = m_points[(m_head + i) % cap];
        if (point.x < xMin || point.x > xMax) {
            continue;
        }
        note(point.x, point.y, point.y);
    }
    return buckets;
}
