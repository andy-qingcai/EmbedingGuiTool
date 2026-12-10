#include "tools/ppk2/presentation/envelope.h"

#include "tools/ppk2/domain/model.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace egt::ppk2::presentation {

EnvelopeBuffer::EnvelopeBuffer(int bucketSamples, int maxBuckets)
    : m_bucketSamples(bucketSamples)
    , m_maxBuckets(maxBuckets)
{
    if (bucketSamples < 1) {
        throw std::invalid_argument("bucketSamples must be >= 1");
    }
    if (maxBuckets < 1) {
        throw std::invalid_argument("maxBuckets must be >= 1");
    }
}

void EnvelopeBuffer::append(const application::SampleBatch &batch)
{
    if (batch.currentUa.isEmpty()) {
        return;
    }
    const qint64 start = batch.startIndex;
    if (!m_nextIndex.has_value()) {
        m_nextIndex = start;
    } else if (start < *m_nextIndex) {
        throw std::invalid_argument("non-monotonic append: start_index moved backwards");
    } else if (start > *m_nextIndex) {
        skipForward(start);
    }
    qint64 index = start;
    for (const float value : batch.currentUa) {
        add(index, value);
        ++index;
    }
    m_nextIndex = index;
}

void EnvelopeBuffer::add(qint64 index, float value)
{
    const qint64 bucketStart = index - index % m_bucketSamples;
    if (!m_openStart.has_value() || bucketStart != *m_openStart) {
        sealOpen();
        m_openStart = bucketStart;
        m_openMin.reset();
        m_openMax.reset();
        m_openCount = 0;
    }
    ++m_openCount;
    const double current = static_cast<double>(value);
    if (!std::isnan(current)) {
        if (!m_openMin.has_value() || current < *m_openMin) {
            m_openMin = current;
        }
        if (!m_openMax.has_value() || current > *m_openMax) {
            m_openMax = current;
        }
        m_openSum += current;
        ++m_openValid;
    }
    m_latest = index;
    if (m_openCount >= m_bucketSamples) {
        sealOpen(); // complete run: seal eagerly so the ring limit is exact
    }
}

void EnvelopeBuffer::skipForward(qint64 start)
{
    qint64 frontier = 0;
    if (m_openStart.has_value()) {
        frontier = *m_openStart + m_bucketSamples;
        if (start < frontier) {
            return; // the hole is inside the open bucket: nothing to synthesise
        }
        sealOpen();
    } else {
        frontier = m_nextIndex.value_or(0);
    }
    qint64 position = frontier;
    while (position + m_bucketSamples <= start) {
        push(Bucket{position, std::nullopt, std::nullopt});
        position += m_bucketSamples;
    }
}

void EnvelopeBuffer::sealOpen()
{
    if (!m_openStart.has_value()) {
        return;
    }
    push(Bucket{*m_openStart, m_openMin, m_openMax, m_openSum, m_openValid});
    m_openStart.reset();
    m_openMin.reset();
    m_openMax.reset();
    m_openSum = 0.0;
    m_openValid = 0;
    m_openCount = 0;
}

void EnvelopeBuffer::push(const Bucket &bucket)
{
    if (static_cast<int>(m_buckets.size()) >= m_maxBuckets) {
        m_buckets.pop_front();
        ++m_dropped;
    }
    m_buckets.push_back(bucket);
    // Always track the oldest retained bucket: a stale origin after eviction
    // would misplace every window()/bucketAt() lookup by one ring slot.
    m_firstStart = m_buckets.front().startIndex;
}

QVector<Bucket> EnvelopeBuffer::buckets() const
{
    QVector<Bucket> out;
    out.reserve(static_cast<int>(m_buckets.size()) + 1);
    for (const Bucket &bucket : m_buckets) {
        out.append(bucket);
    }
    if (m_openStart.has_value()) {
        out.append(Bucket{*m_openStart, m_openMin, m_openMax, m_openSum, m_openValid});
    }
    return out;
}

QVector<Bucket> EnvelopeBuffer::window(qint64 startIndex, qint64 endIndex) const
{
    QVector<Bucket> result;
    if (endIndex <= startIndex) {
        return result;
    }
    if (!m_buckets.empty() && m_firstStart.has_value()) {
        const qint64 aligned = (startIndex / m_bucketSamples) * m_bucketSamples;
        qint64 position = (aligned - *m_firstStart) / m_bucketSamples;
        position = std::max<qint64>(0, position);
        while (position < static_cast<qint64>(m_buckets.size())) {
            const Bucket &bucket = m_buckets[static_cast<size_t>(position)];
            if (bucket.startIndex >= endIndex) {
                break;
            }
            if (bucket.startIndex + m_bucketSamples > startIndex) {
                result.append(bucket);
            }
            ++position;
        }
    }
    if (m_openStart.has_value() && *m_openStart < endIndex
        && *m_openStart + m_bucketSamples > startIndex) {
        result.append(Bucket{*m_openStart, m_openMin, m_openMax, m_openSum, m_openValid});
    }
    return result;
}

std::optional<Bucket> EnvelopeBuffer::bucketAt(qint64 index) const
{
    const qint64 bucketStart = (index / m_bucketSamples) * m_bucketSamples;
    if (m_openStart.has_value() && *m_openStart == bucketStart) {
        return Bucket{bucketStart, m_openMin, m_openMax, m_openSum, m_openValid};
    }
    if (!m_firstStart.has_value()) {
        return std::nullopt;
    }
    const qint64 position = (bucketStart - *m_firstStart) / m_bucketSamples;
    if (position >= 0 && position < static_cast<qint64>(m_buckets.size())) {
        const Bucket &bucket = m_buckets[static_cast<size_t>(position)];
        if (bucket.startIndex == bucketStart) {
            return bucket;
        }
    }
    return std::nullopt;
}

RangeStats EnvelopeBuffer::rangeStats(qint64 startIndex, qint64 endIndex) const
{
    RangeStats stats;
    for (const Bucket &bucket : window(startIndex, endIndex)) {
        if (!bucket.minUa.has_value() || !bucket.maxUa.has_value()
            || bucket.validSamples <= 0) {
            continue;
        }
        if (!stats.has) {
            stats.has = true;
            stats.minUa = *bucket.minUa;
            stats.maxUa = *bucket.maxUa;
        } else {
            stats.minUa = std::min(stats.minUa, *bucket.minUa);
            stats.maxUa = std::max(stats.maxUa, *bucket.maxUa);
        }
        stats.samples += bucket.validSamples;
        stats.durationS += static_cast<double>(bucket.validSamples)
            / domain::kSampleRateHz;
        stats.meanUa += bucket.sumUa;
        stats.chargeUc += bucket.sumUa / domain::kSampleRateHz;
    }
    if (stats.has && stats.samples > 0) {
        stats.meanUa /= static_cast<double>(stats.samples);
    }
    return stats;
}

std::optional<qint64> EnvelopeBuffer::firstIndex() const
{
    if (!m_buckets.empty()) {
        return m_buckets.front().startIndex;
    }
    if (m_openStart.has_value()) {
        return m_openStart;
    }
    return std::nullopt;
}

int EnvelopeBuffer::size() const
{
    return static_cast<int>(m_buckets.size()) + (m_openStart.has_value() ? 1 : 0);
}

void EnvelopeBuffer::clear()
{
    m_buckets.clear();
    m_firstStart.reset();
    m_latest = -1;
    m_nextIndex.reset();
    m_openStart.reset();
    m_openMin.reset();
    m_openMax.reset();
    m_openCount = 0;
}

} // namespace egt::ppk2::presentation
