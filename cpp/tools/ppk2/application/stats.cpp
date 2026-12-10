#include "tools/ppk2/application/stats.h"

#include <cmath>
#include <limits>

namespace egt::ppk2::application {

namespace {
/// Charge unit factor: 1 uA over one 10 us sample period is 1e-5 uC.
constexpr double kChargePerSampleUa = 1e-5;
}

RunningStats::RunningStats(Clock *clock, int vddMv)
    : m_clock(clock)
    , m_vddV(static_cast<double>(vddMv) / 1000.0)
{
}

void RunningStats::add(const SampleBatch &batch)
{
    if (!m_firstMonoNs.has_value()) {
        m_firstMonoNs = m_clock->monotonicNs();
    }
    m_nSamples += batch.size();
    m_missedSamples += batch.missed;
    double total = m_totalUa;
    qint64 finite = m_finiteCount;
    double charge = m_chargeUc;
    double energy = m_energyUj;
    std::optional<double> low = m_minUa;
    std::optional<double> high = m_maxUa;
    for (const float value : batch.currentUa) {
        const double current = static_cast<double>(value);
        if (!std::isfinite(current)) {
            continue;
        }
        ++finite;
        total += current;
        charge += current * kChargePerSampleUa;
        energy += current * m_vddV * kChargePerSampleUa;
        if (!low.has_value() || current < *low) {
            low = current;
        }
        if (!high.has_value() || current > *high) {
            high = current;
        }
    }
    m_totalUa = total;
    m_finiteCount = finite;
    m_chargeUc = charge;
    m_energyUj = energy;
    m_minUa = low;
    m_maxUa = high;
}

void RunningStats::setVddMv(int vddMv)
{
    m_vddV = static_cast<double>(vddMv) / 1000.0;
}

void RunningStats::reset()
{
    m_nSamples = 0;
    m_finiteCount = 0;
    m_totalUa = 0.0;
    m_minUa.reset();
    m_maxUa.reset();
    m_chargeUc = 0.0;
    m_energyUj = 0.0;
    m_missedSamples = 0;
    m_firstMonoNs.reset();
}

PowerStats RunningStats::snapshot() const
{
    PowerStats stats;
    stats.nSamples = m_nSamples;
    stats.durationS = static_cast<double>(m_nSamples) / domain::kSampleRateHz;
    if (m_finiteCount > 0) {
        stats.meanUa = m_totalUa / static_cast<double>(m_finiteCount);
    } else if (m_nSamples > 0) {
        // Samples arrived but not one was valid: nothing was summed, so there is
        // no mean. NaN - 0.0 would read as a measured zero current.
        stats.meanUa = std::numeric_limits<double>::quiet_NaN();
    } else {
        stats.meanUa = 0.0;
    }
    stats.minUa = m_minUa;
    stats.maxUa = m_maxUa;
    stats.chargeUc = m_chargeUc;
    stats.energyUj = m_energyUj;
    stats.missedSamples = m_missedSamples;
    stats.measuredRateHz = measuredRateHz();
    return stats;
}

double RunningStats::measuredRateHz() const
{
    if (!m_firstMonoNs.has_value() || m_nSamples == 0) {
        return 0.0;
    }
    const double elapsedS =
        static_cast<double>(m_clock->monotonicNs() - *m_firstMonoNs) / 1e9;
    if (elapsedS <= 0.0) {
        return 0.0;
    }
    return static_cast<double>(m_nSamples) / elapsedS;
}

} // namespace egt::ppk2::application
