#pragma once

#include "tools/imu/domain/Messages.h"

#include <QList>
#include <QtGlobal>

#include <vector>

namespace egt::imu::domain {

/// Bounded ring of IMU samples plus the link statistics derived while adding
/// them. The capacity is fixed at construction; eviction is O(1) and never
/// reallocates, so a long session cannot grow memory without bound.
class SampleHistory {
public:
    static constexpr int kDefaultCapacity = 120000;

    explicit SampleHistory(int capacity = kDefaultCapacity);

    void clear();
    void add(const ImuSample &sample);

    bool isEmpty() const { return m_size == 0; }
    int size() const { return m_size; }
    int capacity() const { return m_capacity; }

    /// 0 = oldest retained sample.
    const ImuSample &at(int index) const;
    const ImuSample &latest() const;

    /// Oldest-to-newest copy of the last `count` samples (at most size()).
    QList<ImuSample> recent(int count) const;

    quint64 totalSamples() const { return m_total; }
    quint64 lostSamples() const { return m_lost; }
    quint64 gapEvents() const { return m_gaps; }
    /// Sequence discontinuities too large to be a plausible gap (device reset).
    quint64 seqResets() const { return m_resets; }

    /// Sampling rate from the device timestamps over the most recent window
    /// (wraparound-safe). 0 while fewer than two samples are known or when the
    /// timestamps do not advance.
    double rateHz() const;

private:
    ImuSample &slotAt(int index);
    const ImuSample &slotAt(int index) const;

    int m_capacity = kDefaultCapacity;
    std::vector<ImuSample> m_ring;
    int m_head = 0; // index of the oldest sample
    int m_size = 0;

    quint64 m_total = 0;
    quint64 m_lost = 0;
    quint64 m_gaps = 0;
    quint64 m_resets = 0;
    quint16 m_lastSeq = 0;
    bool m_hasLastSeq = false;
};

} // namespace egt::imu::domain
