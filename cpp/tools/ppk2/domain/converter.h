#pragma once

#include "tools/ppk2/domain/model.h"

namespace egt::ppk2::domain {

/// 1.8 V / 2^17: the official ADC full-scale factor.
inline constexpr double kAdcMultiplier = 1.8 / 163840.0;

/// Rolling-average coefficients of the official spike filter.
struct SpikeFilterParams {
    double alpha = 0.18;
    double alpha5 = 0.06;
    int samples = 3;
};

/// Stateful converter, one instance per measurement. Output unit: uA.
///
/// Matches Nordic's pc-nrfconnect-ppk getAdcResult term by term: per-range
/// O/S/I/GS/GI/R/UG coefficients, S/I correction terms using VDD, an
/// exponential rolling average (alpha = 0.18, alpha5 = 0.06 on range 4), a
/// spike window of 3 samples after a range switch, and the first 2 samples on
/// range 4 inheriting the previous rolling value.
class SampleConverter {
public:
    SampleConverter(const CalibrationTable &calibration, int vddMv,
                    SpikeFilterParams params = {});

    /// Convert one sample word to a current in uA.
    double convert(const SampleWord &word);

    /// A new VDD estimate for the S/I correction terms (filter state kept).
    void updateVdd(int vddMv);

    /// Forget every filter state (a fresh measurement starts here).
    void reset();

private:
    double spikeFilter(double amps, int range);

    CalibrationTable m_calibration;
    double m_vddV = 5.0;
    SpikeFilterParams m_params;
    std::optional<double> m_rollingAvg;
    std::optional<double> m_rollingAvg4;
    std::optional<int> m_prevRange;
    int m_afterSpike = 0;
    int m_consecutiveRangeSamples = 0;
};

} // namespace egt::ppk2::domain
