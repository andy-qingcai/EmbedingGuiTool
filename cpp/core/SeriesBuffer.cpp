#include "core/SeriesBuffer.h"

#include <algorithm>
#include <cmath>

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

void SeriesBuffer::setTransform(double gain, double offset)
{
    QMutexLocker locker(&m_mutex);
    if (!std::isfinite(gain) || !std::isfinite(offset)) {
        return;
    }
    m_gain = gain;
    m_offset = offset;
}

double SeriesBuffer::gain() const
{
    QMutexLocker locker(&m_mutex);
    return m_gain;
}

double SeriesBuffer::offset() const
{
    QMutexLocker locker(&m_mutex);
    return m_offset;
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

SeriesValueAtX SeriesBuffer::valueAt(double x) const
{
    QMutexLocker locker(&m_mutex);
    const qsizetype cap = static_cast<qsizetype>(m_points.size());
    auto rawPoint = [this, cap](qsizetype index) -> const PlotPoint & {
        return m_points[(m_head + index) % cap];
    };
    if (m_size > 0) {
        const double first = rawPoint(0).x;
        const double last = rawPoint(m_size - 1).x;
        if (x >= first && x <= last) {
            qsizetype low = 0;
            qsizetype high = m_size - 1;
            while (low < high) {
                const qsizetype mid = low + (high - low) / 2;
                if (rawPoint(mid).x < x) {
                    low = mid + 1;
                } else {
                    high = mid;
                }
            }
            qsizetype best = low;
            if (low > 0) {
                const double before = std::abs(rawPoint(low - 1).x - x);
                const double after = std::abs(rawPoint(low).x - x);
                if (before <= after) {
                    best = low - 1;
                }
            }
            const PlotPoint &point = rawPoint(best);
            const double y = point.y * m_gain + m_offset;
            return {true, false, point.x, y, y, y};
        }
    }
    if (!m_history.empty()) {
        auto it = std::lower_bound(m_history.cbegin(), m_history.cend(), x,
                                   [](const HistoryBlock &block, double value) {
                                       return block.x1 < value;
                                   });
        if (it != m_history.cend() && x >= it->x0) {
            const double low = it->min * m_gain + m_offset;
            const double high = it->max * m_gain + m_offset;
            return {true, true, x, (low + high) / 2.0,
                    m_gain >= 0 ? low : high, m_gain >= 0 ? high : low};
        }
    }
    return {};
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
        const double low = block.min * m_gain + m_offset;
        const double high = block.max * m_gain + m_offset;
        note(block.x0, m_gain >= 0 ? low : high, m_gain >= 0 ? high : low);
        note(block.x1, m_gain >= 0 ? low : high, m_gain >= 0 ? high : low);
        note((block.x0 + block.x1) / 2, m_gain >= 0 ? low : high,
             m_gain >= 0 ? high : low);
    }
    const qsizetype cap = static_cast<qsizetype>(m_points.size());
    for (qsizetype i = 0; i < m_size; ++i) {
        const PlotPoint &point = m_points[(m_head + i) % cap];
        if (point.x < xMin || point.x > xMax) {
            continue;
        }
        const double y = point.y * m_gain + m_offset;
        note(point.x, y, y);
    }
    return buckets;
}
