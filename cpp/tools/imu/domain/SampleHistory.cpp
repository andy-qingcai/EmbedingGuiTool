#include "tools/imu/domain/SampleHistory.h"

#include <algorithm>

namespace egt::imu::domain {
namespace {
constexpr int kRateWindow = 400;
constexpr quint16 kPlausibleGap = 1000;
} // namespace

SampleHistory::SampleHistory(int capacity)
    : m_capacity(std::max(1, capacity)), m_ring(static_cast<size_t>(std::max(1, capacity)))
{
}

void SampleHistory::clear()
{
    m_head = 0;
    m_size = 0;
    m_total = 0;
    m_lost = 0;
    m_gaps = 0;
    m_resets = 0;
    m_lastSeq = 0;
    m_hasLastSeq = false;
}

void SampleHistory::add(const ImuSample &sample)
{
    if (m_hasLastSeq) {
        const quint16 delta = static_cast<quint16>(sample.sampleSeq - m_lastSeq);
        if (delta == 0) {
            // Duplicate or out-of-order repeat: neither lost nor a new gap.
        } else if (delta <= kPlausibleGap) {
            if (delta > 1) {
                m_lost += static_cast<quint64>(delta - 1);
                ++m_gaps;
            }
        } else {
            // A device reset restarts the counter; counting ~65k lost samples
            // would be misleading.
            ++m_resets;
        }
    }
    m_lastSeq = sample.sampleSeq;
    m_hasLastSeq = true;

    if (m_size < m_capacity) {
        slotAt(m_size) = sample;
        ++m_size;
    } else {
        slotAt(0) = sample;
        m_head = (m_head + 1) % m_capacity;
    }
    ++m_total;
}

ImuSample &SampleHistory::slotAt(int index)
{
    return m_ring[static_cast<size_t>((m_head + index) % m_capacity)];
}

const ImuSample &SampleHistory::slotAt(int index) const
{
    return m_ring[static_cast<size_t>((m_head + index) % m_capacity)];
}

const ImuSample &SampleHistory::at(int index) const
{
    const int clamped = std::clamp(index, 0, std::max(0, m_size - 1));
    return slotAt(clamped);
}

const ImuSample &SampleHistory::latest() const
{
    return slotAt(std::max(0, m_size - 1));
}

QList<ImuSample> SampleHistory::recent(int count) const
{
    QList<ImuSample> result;
    const int wanted = std::clamp(count, 0, m_size);
    result.reserve(wanted);
    for (int i = m_size - wanted; i < m_size; ++i) {
        result.append(slotAt(i));
    }
    return result;
}

double SampleHistory::rateHz() const
{
    const int count = std::min(m_size, kRateWindow);
    if (count < 2) {
        return 0.0;
    }
    const quint32 first = slotAt(m_size - count).deviceTimeMs;
    const quint32 last = slotAt(m_size - 1).deviceTimeMs;
    // Unsigned subtraction cast to signed is the wraparound-safe difference.
    const qint32 spanMs = static_cast<qint32>(last - first);
    if (spanMs <= 0) {
        return 0.0;
    }
    return (count - 1) * 1000.0 / static_cast<double>(spanMs);
}

} // namespace egt::imu::domain
