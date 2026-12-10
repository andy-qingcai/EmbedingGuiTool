#pragma once

#include "tools/ppk2/application/dtos.h"
#include "tools/ppk2/domain/converter.h"
#include "tools/ppk2/domain/protocol.h"

namespace egt::ppk2::application {

/// Upper bound for NaN placeholders inserted for one counter gap. A real gap is
/// at most kCounterMod-1, so this only guards pathological parser states (same
/// defensive cap as the verified ppk2_mcp implementation).
inline constexpr int kMaxGapInsert = 1 << 16;

/// Turns raw stream bytes into per-measurement sample batches (PROCESSING stage).
///
/// One instance per measurement: a fresh SampleConverter reproduces the official
/// AVERAGE_START reset; never reuse one across measurements.
class SamplePipeline {
public:
    SamplePipeline(const domain::CalibrationTable &calibration, int vddMv,
                   qint64 startIndex = 0);

    /// Process one raw read; returns the samples it completed.
    SampleBatch feed(const QByteArray &data, qint64 timestampNs);

    /// Index the next batch will begin at (strictly increasing per sample).
    qint64 startIndex() const { return m_nextIndex; }
    /// Stream bytes buffered inside the parser (a partial < 4 byte word).
    int pendingBytes() const { return m_parser.pendingBytes(); }

    /// Apply a new conversion VDD mid-measurement (filter state is kept).
    void setVddMv(int vddMv);
    /// Start over: parser remainder, counter tracking, converter and index.
    void reset();

private:
    domain::CalibrationTable m_calibration;
    int m_vddMv = 5000;
    qint64 m_baseIndex = 0;
    domain::SampleStreamParser m_parser;
    domain::SampleConverter m_converter;
    qint64 m_nextIndex = 0;
    std::optional<int> m_prevCounter;
};

} // namespace egt::ppk2::application
