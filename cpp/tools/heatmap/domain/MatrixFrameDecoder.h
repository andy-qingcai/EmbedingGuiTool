#pragma once

#include "tools/heatmap/domain/FrameData.h"
#include "tools/heatmap/domain/FrameSpec.h"

#include <QByteArray>
#include <QList>

namespace egt::heatmap {

/// Synchronises and decodes fixed binary matrix frames. Stateful across chunks;
/// call feed() from one thread only. Pure: no I/O, no Widgets.
class MatrixFrameDecoder {
public:
    explicit MatrixFrameDecoder(FrameSpec spec = {});

    void setSpec(const FrameSpec &spec);
    const FrameSpec &spec() const { return m_spec; }
    void reset();

    QList<FrameData> feed(const QByteArray &bytes, qint64 timestampNs);
    quint64 skippedBytes() const { return m_skippedBytes; }
    quint64 badFrames() const { return m_badFrames; }

private:
    double readCell(const QByteArray &frame, int cellIndex) const;

    FrameSpec m_spec;
    QByteArray m_buffer;
    bool m_synced = false;
    quint64 m_skippedBytes = 0;
    quint64 m_badFrames = 0;
};

} // namespace egt::heatmap
