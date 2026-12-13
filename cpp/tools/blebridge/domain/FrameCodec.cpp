#include "tools/blebridge/domain/FrameCodec.h"

namespace egt::blebridge::proto {
namespace {

/// Build the 256-entry CRC table once (the polynomial has no reflection).
struct CrcTable {
    quint16 entries[256] = {};

    CrcTable()
    {
        for (int byte = 0; byte < 256; ++byte) {
            quint16 crc = static_cast<quint16>(byte << 8);
            for (int bit = 0; bit < 8; ++bit) {
                if ((crc & 0x8000U) != 0U) {
                    crc = static_cast<quint16>((crc << 1) ^ 0x1021U);
                } else {
                    crc = static_cast<quint16>(crc << 1);
                }
            }
            entries[byte] = crc;
        }
    }
};

const CrcTable &crcTable()
{
    static const CrcTable table;
    return table;
}

} // namespace

quint16 crc16CcittFalse(const QByteArray &data)
{
    const CrcTable &table = crcTable();
    quint16 crc = 0xFFFF;
    for (char raw : data) {
        const quint8 byte = static_cast<quint8>(raw);
        crc = static_cast<quint16>((crc << 8)
                                   ^ table.entries[((crc >> 8) ^ byte) & 0xFF]);
    }
    return crc;
}

bool isEventCommand(quint8 cmd)
{
    return (cmd >= 0x20 && cmd <= 0x25) || cmd == 0x8E;
}

bool isResponseCommand(quint8 cmd)
{
    return (cmd & 0x80) != 0 && !isEventCommand(cmd);
}

bool encodeFrame(quint8 cmd, quint8 seq, const QByteArray &payload, QByteArray *out,
                 QString *error)
{
    if (payload.size() > kMaxPayload) {
        if (error != nullptr) {
            *error = QStringLiteral("payload length %1 exceeds %2").arg(payload.size()).arg(kMaxPayload);
        }
        return false;
    }
    if (out == nullptr) {
        return false;
    }
    QByteArray body;
    body.reserve(2 + payload.size());
    body.append(static_cast<char>(cmd));
    body.append(static_cast<char>(seq));
    body.append(payload);
    const quint16 crc = crc16CcittFalse(body);

    QByteArray frame;
    frame.reserve(kFrameOverhead + payload.size());
    frame.append(static_cast<char>(kSof));
    frame.append(static_cast<char>(payload.size() & 0xFF));
    frame.append(static_cast<char>((payload.size() >> 8) & 0xFF));
    frame.append(body);
    frame.append(static_cast<char>(crc & 0xFF));
    frame.append(static_cast<char>(crc >> 8));
    *out = frame;
    return true;
}

void StreamParser::reset()
{
    m_counters = Counters{};
    resetAttempt();
}

void StreamParser::resetAttempt()
{
    m_state = State::WaitSof;
    m_lenLow = 0;
    m_frameLen = 0;
    m_headerRest.clear();
    m_payload.clear();
    m_crcBytes.clear();
}

void StreamParser::abortAttempt(int attemptBytes, bool crcError)
{
    m_counters.bytesDropped += static_cast<quint64>(attemptBytes);
    ++m_counters.resyncs;
    if (crcError) {
        ++m_counters.crcErrors;
    }
    resetAttempt();
}

QVector<Frame> StreamParser::feed(const QByteArray &data)
{
    QVector<Frame> frames;
    m_counters.bytesFed += static_cast<quint64>(data.size());
    for (char raw : data) {
        feedByte(static_cast<quint8>(raw), &frames);
    }
    return frames;
}

void StreamParser::feedByte(quint8 byte, QVector<Frame> *frames)
{
    switch (m_state) {
    case State::WaitSof:
        if (byte == kSof) {
            m_state = State::GotSof;
        } else {
            ++m_counters.bytesDropped;
        }
        return;

    case State::GotSof:
        m_lenLow = byte;
        m_state = State::ReadLen;
        return;

    case State::ReadLen: {
        m_frameLen = static_cast<int>(m_lenLow) | (static_cast<int>(byte) << 8);
        if (m_frameLen > kMaxPayload) {
            // SOF + the two LEN bytes are bogus; rescan from the next byte.
            abortAttempt(3, false);
        } else {
            m_state = State::ReadHeaderRest;
        }
        return;
    }

    case State::ReadHeaderRest:
        m_headerRest.append(static_cast<char>(byte));
        if (m_headerRest.size() == 2) {
            m_state = m_frameLen == 0 ? State::CheckCrc : State::ReadPayload;
        }
        return;

    case State::ReadPayload:
        m_payload.append(static_cast<char>(byte));
        if (m_payload.size() == m_frameLen) {
            m_state = State::CheckCrc;
        }
        return;

    case State::CheckCrc:
        m_crcBytes.append(static_cast<char>(byte));
        if (m_crcBytes.size() == kCrcLen) {
            const quint8 cmd = static_cast<quint8>(m_headerRest.at(0));
            const quint8 seq = static_cast<quint8>(m_headerRest.at(1));
            QByteArray body;
            body.reserve(2 + m_payload.size());
            body.append(static_cast<char>(cmd));
            body.append(static_cast<char>(seq));
            body.append(m_payload);
            const quint16 rxCrc = static_cast<quint16>(
                static_cast<quint8>(m_crcBytes.at(0))
                | (static_cast<quint16>(static_cast<quint8>(m_crcBytes.at(1))) << 8));
            if (rxCrc == crc16CcittFalse(body)) {
                ++m_counters.framesOk;
                Frame frame;
                frame.cmd = cmd;
                frame.seq = seq;
                frame.payload = m_payload;
                frames->append(frame);
                resetAttempt();
            } else {
                abortAttempt(kHeaderLen + m_frameLen + kCrcLen, true);
            }
        }
        return;
    }
}

} // namespace egt::blebridge::proto
