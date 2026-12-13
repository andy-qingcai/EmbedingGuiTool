#include "tools/imu/domain/AmspProtocol.h"

#include <algorithm>

namespace egt::imu::domain {
namespace {

int findSof(const QByteArray &buffer)
{
    const int limit = buffer.size() - 1;
    for (int i = 0; i < limit; ++i) {
        if (static_cast<quint8>(buffer.at(i)) == kSof1
            && static_cast<quint8>(buffer.at(i + 1)) == kSof2) {
            return i;
        }
    }
    return -1;
}

quint16 readU16Le(const QByteArray &buffer, int offset)
{
    return static_cast<quint16>(static_cast<quint8>(buffer.at(offset))
                                | (static_cast<quint16>(static_cast<quint8>(buffer.at(offset + 1)))
                                   << 8));
}

} // namespace

quint16 crc16CcittFalse(const char *data, int size)
{
    quint16 crc = 0xFFFF;
    for (int i = 0; i < size; ++i) {
        crc ^= static_cast<quint16>(static_cast<quint8>(data[i])) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000) != 0) {
                crc = static_cast<quint16>((crc << 1) ^ 0x1021);
            } else {
                crc = static_cast<quint16>(crc << 1);
            }
        }
    }
    return crc;
}

quint16 crc16CcittFalse(const QByteArray &data)
{
    return crc16CcittFalse(data.constData(), data.size());
}

QByteArray encodeFrame(quint8 type, quint8 seq, const QByteArray &payload)
{
    if (payload.size() > kMaxPayloadBytes) {
        return {};
    }
    QByteArray frame;
    frame.reserve(kHeaderBytes + payload.size() + kCrcBytes);
    frame.append(static_cast<char>(kSof1));
    frame.append(static_cast<char>(kSof2));
    frame.append(static_cast<char>(type));
    frame.append(static_cast<char>(payload.size()));
    frame.append(static_cast<char>(seq));
    frame.append(payload);
    const quint16 crc = crc16CcittFalse(frame.constData() + 2, frame.size() - 2);
    frame.append(static_cast<char>(crc & 0xFF));
    frame.append(static_cast<char>((crc >> 8) & 0xFF));
    return frame;
}

QByteArray encodeFrame(const Frame &frame)
{
    return encodeFrame(frame.type, frame.seq, frame.payload);
}

QList<Frame> FrameParser::feed(const QByteArray &bytes)
{
    QList<Frame> frames;
    if (!bytes.isEmpty()) {
        m_buffer.append(bytes);
    }

    for (;;) {
        const int start = findSof(m_buffer);
        if (start < 0) {
            // No SOF pair anywhere. Keep a trailing 0x55: the next chunk may
            // start with 0xAA and complete the pair.
            const int keep = (!m_buffer.isEmpty()
                              && static_cast<quint8>(m_buffer.at(m_buffer.size() - 1))
                                     == kSof1)
                                 ? 1
                                 : 0;
            m_discardedBytes += static_cast<quint64>(m_buffer.size() - keep);
            if (keep != 0) {
                m_buffer = m_buffer.right(1);
            } else {
                m_buffer.clear();
            }
            break;
        }
        if (start > 0) {
            m_discardedBytes += static_cast<quint64>(start);
            m_buffer.remove(0, start);
        }
        if (m_buffer.size() < kHeaderBytes) {
            break; // wait for the rest of the header
        }

        const int length = static_cast<quint8>(m_buffer.at(3));
        const int total = kHeaderBytes + length + kCrcBytes;
        if (total > kArithmeticMaxFrameBytes) {
            // Unreachable with a u8 LEN, but keeps the invariant explicit.
            ++m_discardedBytes;
            m_buffer.remove(0, 1);
            continue;
        }
        if (m_buffer.size() < total) {
            break; // partial frame, wait for more bytes
        }

        const quint16 expected = crc16CcittFalse(m_buffer.constData() + 2, total - kCrcBytes - 2);
        const quint16 actual = readU16Le(m_buffer, total - kCrcBytes);
        if (expected != actual) {
            ++m_crcErrors;
            ++m_discardedBytes;
            m_buffer.remove(0, 1); // restart the SOF search one byte later
            continue;
        }

        Frame frame;
        frame.type = static_cast<quint8>(m_buffer.at(2));
        frame.seq = static_cast<quint8>(m_buffer.at(4));
        frame.payload = m_buffer.mid(kHeaderBytes, length);
        frames.append(frame);
        ++m_frames;
        m_buffer.remove(0, total);
    }

    // A bogus LEN can never hold more than a maximum frame. If the buffer has
    // grown past that, the header is certainly not a real frame start.
    while (m_buffer.size() > kMaxFrameBytes) {
        ++m_discardedBytes;
        m_buffer.remove(0, 1);
        const int start = findSof(m_buffer);
        if (start < 0) {
            m_discardedBytes += static_cast<quint64>(m_buffer.size());
            m_buffer.clear();
            break;
        }
        if (start > 0) {
            m_discardedBytes += static_cast<quint64>(start);
            m_buffer.remove(0, start);
        }
    }

    return frames;
}

void FrameParser::reset()
{
    m_buffer.clear();
    m_frames = 0;
    m_crcErrors = 0;
    m_discardedBytes = 0;
}

} // namespace egt::imu::domain
