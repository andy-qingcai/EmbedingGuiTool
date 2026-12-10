#pragma once

#include "tools/ppk2/application/dtos.h"

#include <QMetaType>
#include <QVector>

#include <deque>
#include <optional>

namespace egt::ppk2::presentation {

/// One envelope column: the (min, max) of a fixed run of samples.
struct Bucket {
    qint64 startIndex = 0;
    std::optional<double> minUa;
    std::optional<double> maxUa;
    double sumUa = 0.0;
    qint64 validSamples = 0;

    bool isGap() const { return !minUa.has_value(); }
    std::optional<double> midUa() const
    {
        if (!minUa.has_value() || !maxUa.has_value()) {
            return std::nullopt;
        }
        return (*minUa + *maxUa) / 2.0;
    }
};

struct RangeStats {
    bool has = false;
    qint64 samples = 0;
    double meanUa = 0.0;
    double minUa = 0.0;
    double maxUa = 0.0;
    double chargeUc = 0.0;
    double durationS = 0.0;
};

/// Ring of per-bucket (startIndex, min, max, sum, count) rows built from samples.
///
/// Batches must arrive in stream order (monotonically growing startIndex); a
/// backward index throws std::invalid_argument. A forward jump (a batch dropped
/// by the display bridge) synthesises gap buckets so the ring stays contiguous.
class EnvelopeBuffer {
public:
    explicit EnvelopeBuffer(int bucketSamples = 50, int maxBuckets = 200000);

    void append(const application::SampleBatch &batch);
    void clear();

    QVector<Bucket> buckets() const;
    QVector<Bucket> window(qint64 startIndex, qint64 endIndex) const;
    std::optional<Bucket> bucketAt(qint64 index) const;
    RangeStats rangeStats(qint64 startIndex, qint64 endIndex) const;

    int bucketSamples() const { return m_bucketSamples; }
    int maxBuckets() const { return m_maxBuckets; }
    qint64 latestIndex() const { return m_latest; }
    std::optional<qint64> firstIndex() const;
    quint64 dropped() const { return m_dropped; }
    int size() const;

private:
    void add(qint64 index, float value);
    void skipForward(qint64 start);
    void sealOpen();
    void push(const Bucket &bucket);

    int m_bucketSamples = 50;
    int m_maxBuckets = 200000;
    std::deque<Bucket> m_buckets;
    std::optional<qint64> m_firstStart;
    quint64 m_dropped = 0;
    qint64 m_latest = -1;
    std::optional<qint64> m_nextIndex;
    std::optional<qint64> m_openStart;
    std::optional<double> m_openMin;
    std::optional<double> m_openMax;
    double m_openSum = 0.0;
    qint64 m_openValid = 0;
    int m_openCount = 0;
};

} // namespace egt::ppk2::presentation

Q_DECLARE_METATYPE(egt::ppk2::presentation::RangeStats)
