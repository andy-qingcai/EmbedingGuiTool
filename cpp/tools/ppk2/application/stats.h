#pragma once

#include "tools/ppk2/application/clock.h"
#include "tools/ppk2/application/dtos.h"

namespace egt::ppk2::application {

/// Default conversion voltage until setVddMv says otherwise (official initial VDD).
inline constexpr int kDefaultVddMv = 5000;

/// Accumulates SampleBatch statistics for one measurement (probe worker only).
///
/// Semantics follow the verified ppk2_mcp implementation:
/// * nSamples counts every sample including NaN placeholders, so the lost
///   fraction is missedSamples / nSamples;
/// * mean/min/max ignore non-finite values; with no finite sample at all,
///   min/max are nullopt and the mean is NaN (0.0 only before any sample);
/// * charge += I * 1e-5 uC and energy += I * vdd_v * 1e-5 uJ per finite sample;
/// * duration = n / 100 kHz; measuredRate = n / monotonic elapsed since the
///   first batch.
class RunningStats {
public:
    explicit RunningStats(Clock *clock, int vddMv = kDefaultVddMv);

    void add(const SampleBatch &batch);
    void setVddMv(int vddMv);
    void reset();
    PowerStats snapshot() const;

private:
    double measuredRateHz() const;

    Clock *m_clock;
    double m_vddV = 5.0;
    qint64 m_nSamples = 0;
    qint64 m_finiteCount = 0;
    double m_totalUa = 0.0;
    std::optional<double> m_minUa;
    std::optional<double> m_maxUa;
    double m_chargeUc = 0.0;
    double m_energyUj = 0.0;
    qint64 m_missedSamples = 0;
    std::optional<qint64> m_firstMonoNs;
};

} // namespace egt::ppk2::application
