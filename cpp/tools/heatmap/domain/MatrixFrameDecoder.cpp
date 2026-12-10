#include "tools/heatmap/domain/MatrixFrameDecoder.h"

#include <QtEndian>

#include <algorithm>

#include <cstring>

namespace egt::heatmap {
namespace {
template <typename T>
T readOrdered(const char *data, bool littleEndian)
{
    T value = 0;
    std::memcpy(&value, data, sizeof(T));
#if Q_BYTE_ORDER == Q_BIG_ENDIAN
    const bool swap = littleEndian;
#else
    const bool swap = !littleEndian;
#endif
    if (swap) {
        value = qbswap(value);
    }
    return value;
}
} // namespace

MatrixFrameDecoder::MatrixFrameDecoder(FrameSpec spec) : m_spec(std::move(spec)) {}

void MatrixFrameDecoder::setSpec(const FrameSpec &spec)
{
    m_spec = spec;
    reset();
}

void MatrixFrameDecoder::reset()
{
    m_buffer.clear();
    m_synced = false;
    m_skippedBytes = 0;
    m_badFrames = 0;
}

QList<FrameData> MatrixFrameDecoder::feed(const QByteArray &bytes, qint64 timestampNs)
{
    QList<FrameData> frames;
    if (bytes.isEmpty()) {
        return frames;
    }
    m_buffer.append(bytes);
    const int frameLength = m_spec.frameLength > 0 ? m_spec.frameLength : m_spec.requiredBytes();
    if (frameLength <= 0) {
        m_buffer.clear();
        return frames;
    }

    while (m_buffer.size() >= frameLength) {
        if (!m_spec.header.isEmpty()) {
            if (!m_synced) {
                const int at = m_buffer.indexOf(m_spec.header);
                if (at < 0) {
                    const qsizetype keep = std::max<qsizetype>(
                        0, m_buffer.size() - (m_spec.header.size() - 1));
                    if (keep > 0) {
                        m_skippedBytes += static_cast<quint64>(keep);
                        m_buffer.remove(0, keep);
                    }
                    return frames;
                }
                if (at > 0) {
                    m_skippedBytes += static_cast<quint64>(at);
                    m_buffer.remove(0, at);
                }
                m_synced = true;
                continue;
            }
            if (!m_buffer.startsWith(m_spec.header)) {
                m_synced = false;
                m_buffer.remove(0, 1);
                ++m_skippedBytes;
                continue;
            }
        }
        const QByteArray frame = m_buffer.left(frameLength);
        m_buffer.remove(0, frameLength);
        const int start = m_spec.header.size() + m_spec.cellOffset;
        if (start + m_spec.payloadBytes() > frame.size()) {
            ++m_badFrames;
            m_synced = false;
            continue;
        }
        FrameData data;
        data.timestampNs = timestampNs;
        data.rows = m_spec.rows;
        data.cols = m_spec.cols;
        data.cells.resize(m_spec.rows * m_spec.cols);
        for (int index = 0; index < data.cells.size(); ++index) {
            data.cells[index] = readCell(frame, index);
        }
        frames.append(data);
        if (!m_spec.header.isEmpty() && !m_buffer.startsWith(m_spec.header)) {
            m_synced = false;
        }
    }
    return frames;
}

double MatrixFrameDecoder::readCell(const QByteArray &frame, int cellIndex) const
{
    const int offset = m_spec.header.size() + m_spec.cellOffset
        + cellIndex * m_spec.cellBytes();
    const char *data = frame.constData() + offset;
    switch (m_spec.format) {
    case CellFormat::U8:
        return static_cast<quint8>(data[0]);
    case CellFormat::S8:
        return static_cast<qint8>(data[0]);
    case CellFormat::U16:
        return readOrdered<quint16>(data, m_spec.littleEndian);
    case CellFormat::S16:
        return readOrdered<qint16>(data, m_spec.littleEndian);
    case CellFormat::U32:
        return readOrdered<quint32>(data, m_spec.littleEndian);
    case CellFormat::S32:
        return readOrdered<qint32>(data, m_spec.littleEndian);
    case CellFormat::F32:
        return readOrdered<float>(data, m_spec.littleEndian);
    }
    return 0;
}

} // namespace egt::heatmap
