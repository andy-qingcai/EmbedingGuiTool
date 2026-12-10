#include "tools/ppk2/domain/converter.h"

#include <algorithm>

namespace egt::ppk2::domain {

SampleConverter::SampleConverter(const CalibrationTable &calibration, int vddMv,
                                 SpikeFilterParams params)
    : m_calibration(calibration)
    , m_vddV(static_cast<double>(vddMv) / 1000.0)
    , m_params(params)
{
}

void SampleConverter::reset()
{
    m_rollingAvg.reset();
    m_rollingAvg4.reset();
    m_prevRange.reset();
    m_afterSpike = 0;
    m_consecutiveRangeSamples = 0;
}

void SampleConverter::updateVdd(int vddMv)
{
    m_vddV = static_cast<double>(vddMv) / 1000.0;
}

double SampleConverter::convert(const SampleWord &word)
{
    const int range = std::min(word.range, kRangeCount - 1);
    const auto index = static_cast<size_t>(range);
    const double gain = m_calibration.ug[index];
    const double resultWithoutGain =
        (static_cast<double>(word.adc14) - m_calibration.o[index])
        * (kAdcMultiplier / m_calibration.r[index]);
    const double amps =
        gain
        * (resultWithoutGain * (m_calibration.gs[index] * resultWithoutGain
                                + m_calibration.gi[index])
           + (m_calibration.s[index] * m_vddV + m_calibration.i[index]));
    return spikeFilter(amps, range) * 1e6;
}

double SampleConverter::spikeFilter(double amps, int range)
{
    const std::optional<double> prevRolling4 = m_rollingAvg4;
    const std::optional<double> prevRolling = m_rollingAvg;

    m_rollingAvg = m_rollingAvg.has_value()
        ? m_params.alpha * amps + (1.0 - m_params.alpha) * *m_rollingAvg
        : std::optional<double>(amps);
    m_rollingAvg4 = m_rollingAvg4.has_value()
        ? m_params.alpha5 * amps + (1.0 - m_params.alpha5) * *m_rollingAvg4
        : std::optional<double>(amps);

    if (!m_prevRange.has_value()) {
        m_prevRange = range;
    }

    if (*m_prevRange != range || m_afterSpike > 0) {
        if (*m_prevRange != range) {
            m_consecutiveRangeSamples = 0;
            m_afterSpike = m_params.samples;
        } else {
            ++m_consecutiveRangeSamples;
        }
        if (range == 4) {
            if (m_consecutiveRangeSamples < 2) {
                m_rollingAvg4 = prevRolling4;
                m_rollingAvg = prevRolling;
            }
            amps = m_rollingAvg4.value_or(amps);
        } else {
            amps = m_rollingAvg.value_or(amps);
        }
        --m_afterSpike;
    }

    m_prevRange = range;
    return amps;
}

} // namespace egt::ppk2::domain
