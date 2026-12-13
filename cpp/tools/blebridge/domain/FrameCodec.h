#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

namespace egt::blebridge::proto {

/// Wire constants of the nRF52840 UART bridge protocol (v1.4.2).
///
/// One frame is
///   SOF(1B, 0x55) | LEN(2B LE, payload length 0..512) | CMD(1B) | SEQ(1B)
///   | PAYLOAD(LEN B) | CRC16(2B LE, CCITT-FALSE over CMD..PAYLOAD)
/// for a fixed overhead of 7 bytes. Requests, responses (CMD | 0x80) and
/// events (0x20..0x25, 0x8E) share the layout.
inline constexpr quint8 kSof = 0x55;
inline constexpr int kMaxPayload = 512;
inline constexpr int kHeaderLen = 5; // SOF + LEN + CMD + SEQ
inline constexpr int kCrcLen = 2;
inline constexpr int kFrameOverhead = kHeaderLen + kCrcLen;

/// CRC16-CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final XOR.
/// Check value: crc16CcittFalse("123456789") == 0x29B1.
quint16 crc16CcittFalse(const QByteArray &data);

/// True for the assigned event command space (0x20..0x25 and the debug 0x8E).
bool isEventCommand(quint8 cmd);

/// True for a response frame command (CMD | 0x80, except the event 0x8E).
bool isResponseCommand(quint8 cmd);

/// One decoded frame.
struct Frame {
    quint8 cmd = 0;
    quint8 seq = 0;
    QByteArray payload;

    bool isEvent() const { return isEventCommand(cmd); }
};

/// Encode one frame. Returns false and fills `error` when the payload is
/// larger than kMaxPayload; `out` is untouched then.
bool encodeFrame(quint8 cmd, quint8 seq, const QByteArray &payload, QByteArray *out,
                 QString *error = nullptr);

/// Streaming frame decoder with sliding resynchronisation.
///
/// Pure state machine: no IO, no threads, no callbacks. Feeding arbitrary
/// chunk boundaries yields the same frames as feeding the whole stream.
/// On an invalid attempt (LEN > 512 or a CRC mismatch) the bytes of that
/// attempt are dropped, `resyncs` is incremented and the parser resumes at
/// the *next* incoming byte (it does not rescan inside the failed attempt).
/// A non-SOF byte while waiting for SOF is dropped immediately.
///
/// Counters are monotonic between resets; the invariant
///   bytesFed == bytesDropped + sum(header + payload + crc of decoded frames)
/// holds for any byte stream.
class StreamParser {
public:
    struct Counters {
        quint64 framesOk = 0;
        quint64 crcErrors = 0;
        quint64 resyncs = 0;
        quint64 bytesDropped = 0;
        quint64 bytesFed = 0;
    };

    void reset();
    QVector<Frame> feed(const QByteArray &data);
    const Counters &counters() const { return m_counters; }

private:
    enum class State { WaitSof, GotSof, ReadLen, ReadHeaderRest, ReadPayload, CheckCrc };

    void feedByte(quint8 byte, QVector<Frame> *frames);
    void abortAttempt(int attemptBytes, bool crcError);
    void resetAttempt();

    Counters m_counters;
    State m_state = State::WaitSof;
    quint8 m_lenLow = 0;
    int m_frameLen = 0;
    QByteArray m_headerRest;
    QByteArray m_payload;
    QByteArray m_crcBytes;
};

} // namespace egt::blebridge::proto
