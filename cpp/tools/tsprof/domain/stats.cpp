#include "tools/tsprof/domain/stats.h"

#include <algorithm>
#include <cmath>

namespace egt::tsprof {

double percentile(const QVector<quint64> &sortedValues, double q)
{
    const qsizetype count = sortedValues.size();
    if (count <= 0) {
        return 0.0;
    }
    if (count == 1) {
        return double(sortedValues.first());
    }
    const double position = double(count - 1) * std::clamp(q, 0.0, 1.0);
    const auto low = qsizetype(std::floor(position));
    const auto high = qsizetype(std::ceil(position));
    if (low == high) {
        return double(sortedValues.at(low));
    }
    const double fraction = position - double(low);
    return double(sortedValues.at(low)) * (1.0 - fraction)
        + double(sortedValues.at(high)) * fraction;
}

Stats describe(QVector<quint64> values)
{
    Stats stats;
    if (values.isEmpty()) {
        return stats;
    }
    std::sort(values.begin(), values.end());

    const quint64 count = quint64(values.size());
    quint64 total = 0;
    for (const quint64 value : values) {
        total += value;
    }
    const double mean = double(total) / double(count);
    double variance = 0.0;
    for (const quint64 value : values) {
        const double delta = double(value) - mean;
        variance += delta * delta;
    }
    variance /= double(count);

    stats.count = count;
    stats.total = total;
    stats.min = values.first();
    stats.max = values.last();
    stats.mean = mean;
    stats.stddev = std::sqrt(variance);
    stats.p50 = percentile(values, 0.50);
    stats.p95 = percentile(values, 0.95);
    stats.p99 = percentile(values, 0.99);
    return stats;
}

} // namespace egt::tsprof
