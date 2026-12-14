#pragma once

#include "tools/modbus/domain/errors.h"
#include "tools/modbus/domain/pdu.h"

#include <QByteArray>

#include <optional>

namespace egt::modbus {

/// MBAP header: transaction id (2), protocol id (2), length (2), unit id (1).
constexpr int MbapHeaderBytes = 7;
/// 1 unit id + 253-byte PDU.
constexpr int MaxMbapPayloadBytes = 254;
/// Header plus payload.
constexpr int MaxMbapFrameBytes = MbapHeaderBytes + MaxMbapPayloadBytes;
/// Scanner buffer bound; a complete frame never needs more than 261 bytes.
constexpr int MaxMbapBufferBytes = 8192;

QByteArray buildMbapFrame(quint16 transactionId, int unitId, const QByteArray &pdu);

struct MbapFrame {
    quint16 transactionId = 0;
    quint16 protocolId = 0;
    int unitId = 0;
    QByteArray pdu;
    QByteArray rawFrame;
};

/// Validate one complete MBAP ADU (protocol id 0, length field exact).
MbapFrame parseMbapFrame(const QByteArray &frame);

/// Incremental MBAP stream parser. Handles split and coalesced frames and
/// bounds its buffer; malformed headers throw ModbusProtocolError.
class MbapStreamParser {
public:
    void append(const QByteArray &bytes);
    std::optional<MbapFrame> next();

    void reset();
    int buffered() const { return static_cast<int>(m_buffer.size()); }
    quint64 droppedBytes() const { return m_droppedBytes; }

private:
    QByteArray m_buffer;
    quint64 m_droppedBytes = 0;
};

} // namespace egt::modbus
