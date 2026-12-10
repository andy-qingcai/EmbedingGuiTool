#include "tools/ppk2/application/pipeline.h"

#include <limits>

namespace egt::ppk2::application {

SamplePipeline::SamplePipeline(const domain::CalibrationTable &calibration, int vddMv,
                               qint64 startIndex)
    : m_calibration(calibration)
    , m_vddMv(vddMv)
    , m_baseIndex(startIndex)
    , m_converter(calibration, vddMv)
    , m_nextIndex(startIndex)
{
}

SampleBatch SamplePipeline::feed(const QByteArray &data, qint64 timestampNs)
{
    const QVector<domain::SampleWord> words = m_parser.feed(data);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    QVector<float> currents;
    QByteArray logic;
    currents.reserve(words.size());
    logic.reserve(words.size());
    int missed = 0;
    for (const domain::SampleWord &word : words) {
        const int gap = domain::counterGap(m_prevCounter, word.counter);
        m_prevCounter = word.counter;
        if (gap > 0) {
            missed += gap;
            const int fill = std::min(gap, kMaxGapInsert);
            for (int i = 0; i < fill; ++i) {
                currents.append(nan);
                logic.append('\0');
            }
        }
        currents.append(static_cast<float>(m_converter.convert(word)));
        logic.append(static_cast<char>(word.logic & 0xFF));
    }
    SampleBatch batch(m_nextIndex, std::move(currents), std::move(logic), missed, timestampNs);
    m_nextIndex += batch.size();
    return batch;
}

void SamplePipeline::setVddMv(int vddMv)
{
    m_vddMv = vddMv;
    m_converter.updateVdd(vddMv);
}

void SamplePipeline::reset()
{
    m_parser.reset();
    m_converter = domain::SampleConverter(m_calibration, m_vddMv);
    m_nextIndex = m_baseIndex;
    m_prevCounter.reset();
}

} // namespace egt::ppk2::application
