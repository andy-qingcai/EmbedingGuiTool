#include "core/SeriesBuffer.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr qsizetype kBlockPoints = 256;
constexpr qsizetype kMaxBlocks = 8192;
constexpr qsizetype kMaxGaps = 4096;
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
        ++m_revision;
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
    ++m_revision;
}

void SeriesBuffer::appendGap()
{
    QMutexLocker locker(&m_mutex);
    double x = 0;
    if (m_size > 0) {
        const qsizetype cap = static_cast<qsizetype>(m_points.size());
        x = m_points[(m_head + m_size - 1) % cap].x;
    } else if (!m_history.empty()) {
        x = m_history.back().x1;
    }
    if (!m_gaps.empty() && m_gaps.back() == x) {
        return;
    }
    if (static_cast<qsizetype>(m_gaps.size()) >= kMaxGaps) {
        m_gaps.pop_front();
    }
    m_gaps.push_back(x);
    ++m_revision;
}

void SeriesBuffer::appendGap(double x)
{
    if (!std::isfinite(x)) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    const auto at = std::upper_bound(m_gaps.begin(), m_gaps.end(), x);
    if (at != m_gaps.begin() && *(at - 1) == x) {
        return;
    }
    if (static_cast<qsizetype>(m_gaps.size()) >= kMaxGaps) {
        m_gaps.pop_front();
    }
    m_gaps.insert(at, x);
    ++m_revision;
}

qsizetype SeriesBuffer::gapCount() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<qsizetype>(m_gaps.size());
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
    m_gaps.clear();
    m_summarized = 0;
    ++m_revision;
}

void SeriesBuffer::setTransform(double gain, double offset)
{
    QMutexLocker locker(&m_mutex);
    if (!std::isfinite(gain) || !std::isfinite(offset)) {
        return;
    }
    m_gain = gain;
    m_offset = offset;
    ++m_revision;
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

quint64 SeriesBuffer::revision() const
{
    QMutexLocker locker(&m_mutex);
    return m_revision;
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
    // History blocks are ordered by x, so a narrow viewport only has to visit
    // the blocks that can intersect it: start at the first block whose right
    // edge is not below xMin and stop at the first block starting right of xMax.
    auto block = std::lower_bound(m_history.cbegin(), m_history.cend(), xMin,
                                  [](const HistoryBlock &candidate, double value) {
                                      return candidate.x1 < value;
                                  });
    for (; block != m_history.cend() && block->x0 <= xMax; ++block) {
        // A coarse block may span many pixel columns; note both ends and the
        // centre so the envelope does not disappear at old zoom levels.
        const double low = block->min * m_gain + m_offset;
        const double high = block->max * m_gain + m_offset;
        note(block->x0, m_gain >= 0 ? low : high, m_gain >= 0 ? high : low);
        note(block->x1, m_gain >= 0 ? low : high, m_gain >= 0 ? high : low);
        note((block->x0 + block->x1) / 2, m_gain >= 0 ? low : high,
             m_gain >= 0 ? high : low);
    }

    // The raw ring is logically x-monotonic, so binary-search the visible
    // slice instead of scanning points the viewport cannot show. `first` is the
    // first index with x >= xMin, `last` the first index with x > xMax.
    const qsizetype cap = static_cast<qsizetype>(m_points.size());
    auto rawX = [this, cap](qsizetype index) {
        return m_points[(m_head + index) % cap].x;
    };
    qsizetype low = 0;
    qsizetype high = m_size;
    while (low < high) {
        const qsizetype mid = low + (high - low) / 2;
        if (rawX(mid) < xMin) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    const qsizetype first = low;
    high = m_size;
    while (low < high) {
        const qsizetype mid = low + (high - low) / 2;
        if (rawX(mid) <= xMax) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    const qsizetype last = low;
    for (qsizetype i = first; i < last; ++i) {
        const PlotPoint &point = m_points[(m_head + i) % cap];
        // The search bounds already guarantee the range for monotonic data;
        // keep the check so out-of-order samples can never leak outside it.
        if (point.x < xMin || point.x > xMax) {
            continue;
        }
        const double y = point.y * m_gain + m_offset;
        note(point.x, y, y);
    }
    // Gaps are few and sorted, so marking the bucket they fall into costs
    // O(log n + visible gaps) rather than another pass over the samples.
    auto gap = std::lower_bound(m_gaps.cbegin(), m_gaps.cend(), xMin);
    for (; gap != m_gaps.cend() && *gap <= xMax; ++gap) {
        // The marker sits on the last sample before the gap; the break belongs
        // to the following pixel column, not to that sample's own column.
        int index = static_cast<int>((*gap - xMin) * scale + 0.5) + 1;
        index = std::clamp(index, 0, pixels - 1);
        buckets[static_cast<size_t>(index)].gapBefore = true;
    }
    return buckets;
}
