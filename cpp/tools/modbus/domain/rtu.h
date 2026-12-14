#pragma once

#include "tools/modbus/domain/errors.h"
#include "tools/modbus/domain/pdu.h"

#include <QByteArray>

#include <optional>

namespace egt::modbus {

/// RTU ADU limit: 1 address + 253 PDU + 2 CRC.
constexpr int MaxRtuFrameBytes = 256;
/// Scanner buffer limit. A valid frame needs 256 bytes; anything beyond this is
/// noise and is trimmed so a stuck stream cannot grow without bound.
constexpr int MaxRtuBufferBytes = 1024;

QByteArray buildRtuRequest(const ModbusRequest &request);
/// Build an RTU response ADU (fake stations and tests use this).
QByteArray buildRtuResponse(int unitId, const QByteArray &pdu);

struct RtuFrame {
    int unitId = 0;
    QByteArray pdu;
};

/// Validate one complete RTU ADU: length 4..256, CRC, known function, and the
/// function's own length rules.
///
/// `expectedUnitId` < 0 accepts any unit id; otherwise it must match.
RtuFrame parseRtuFrame(const QByteArray &frame, int expectedUnitId = -1);

/// Validate `frame` for `request` and decode its PDU.
ModbusResponse parseRtuResponse(const QByteArray &frame, const ModbusRequest &request);

/// Incremental RTU response scanner for a byte stream.
///
/// Frames are delimited by their function's expected length, then CRC-checked.
/// Invalid bytes are skipped one at a time and counted, so line noise cannot
/// permanently wedge the scanner. The buffer is bounded by MaxRtuBufferBytes.
class RtuStreamParser {
public:
    void append(const QByteArray &bytes);
    std::optional<QByteArray> nextFrame();

    void reset();
    int buffered() const { return static_cast<int>(m_buffer.size()); }
    quint64 invalidFrames() const { return m_invalidFrames; }
    quint64 droppedBytes() const { return m_droppedBytes; }

private:
    QByteArray m_buffer;
    quint64 m_invalidFrames = 0;
    quint64 m_droppedBytes = 0;
};

} // namespace egt::modbus
