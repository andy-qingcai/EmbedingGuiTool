#pragma once

#include <QByteArray>
#include <QList>
#include <QtGlobal>

namespace egt::imu::domain {

/// AMSP (Air Mouse Serial Protocol) v1.0 framing.
///
///   +------+------+------+-----+-----+---------+-------+
///   | 0x55 | 0xAA | TYPE | LEN | SEQ | PAYLOAD | CRC16 |
///   +------+------+------+-----+-----+---------+-------+
///
/// CRC-16/CCITT-FALSE over TYPE+LEN+SEQ+PAYLOAD: polynomial 0x1021, initial
/// value 0xFFFF, no input/output reflection, no final XOR. The CRC is stored
/// little-endian after the payload.
///
/// The specification states a 263-byte maximum frame (6 + 255 + 2), but the
/// header it defines is 5 bytes (two SOF + TYPE + LEN + SEQ), so the arithmetic
/// maximum is 5 + 255 + 2 = 262. The parser accepts at most 255 payload bytes
/// and bounds its internal buffer to the documented 263-byte cap.

constexpr quint8 kSof1 = 0x55;
constexpr quint8 kSof2 = 0xAA;
constexpr int kHeaderBytes = 5;
constexpr int kCrcBytes = 2;
constexpr int kMaxPayloadBytes = 255;
/// Documented frame cap (byte 6 does not exist; kept as the buffer bound).
constexpr int kMaxFrameBytes = 263;
/// Length of a frame with a full 255-byte payload.
constexpr int kArithmeticMaxFrameBytes = kHeaderBytes + kMaxPayloadBytes + kCrcBytes; // 262

enum class FrameType : quint8 {
    ImuData = 0x01,
    Status = 0x02,
    Ack = 0x03,
    CalResult = 0x04,
    ParamValue = 0x05,
    QuatData = 0x06,
    SetParam = 0x81,
    GetParam = 0x82,
    Command = 0x83,
};

/// One decoded AMSP frame (without SOF and CRC).
struct Frame {
    quint8 type = 0;
    quint8 seq = 0;
    QByteArray payload;
};

quint16 crc16CcittFalse(const char *data, int size);
quint16 crc16CcittFalse(const QByteArray &data);

/// Encodes one frame with SOF and CRC. Returns an empty array when the payload
/// exceeds 255 bytes (the LEN field is one byte).
QByteArray encodeFrame(quint8 type, quint8 seq, const QByteArray &payload);
QByteArray encodeFrame(const Frame &frame);

/// Streaming parser with sliding resynchronisation.
///
/// Bytes are appended to an internal buffer; complete, CRC-valid frames are
/// returned in arrival order. On a CRC failure or an impossible header the
/// parser drops exactly one byte and re-scans for SOF, so a valid frame that
/// follows a corrupt one is still recovered. Partial frames stay buffered until
/// the next call.
class FrameParser {
public:
    QList<Frame> feed(const QByteArray &bytes);
    void reset();

    quint64 frames() const { return m_frames; }
    quint64 crcErrors() const { return m_crcErrors; }
    quint64 discardedBytes() const { return m_discardedBytes; }
    int bufferedBytes() const { return m_buffer.size(); }

private:
    QByteArray m_buffer;
    quint64 m_frames = 0;
    quint64 m_crcErrors = 0;
    quint64 m_discardedBytes = 0;
};

} // namespace egt::imu::domain
