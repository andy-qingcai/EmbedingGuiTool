#include "tools/modbus/domain/rtu.h"

#include "tools/modbus/domain/crc.h"

#include <algorithm>

namespace egt::modbus {

QByteArray buildRtuRequest(const ModbusRequest &request)
{
    request.validate();
    QByteArray body;
    body.append(static_cast<char>(request.unitId));
    body.append(request.encodePdu());
    const QByteArray frame = appendCrc(body);
    if (frame.size() > MaxRtuFrameBytes) {
        throw ModbusValidationError(
            QStringLiteral("RTU 帧长度 %1 超过 %2 字节上限")
                .arg(frame.size())
                .arg(MaxRtuFrameBytes)
                .toStdString());
    }
    return frame;
}

QByteArray buildRtuResponse(int unitId, const QByteArray &pdu)
{
    if (unitId < 0 || unitId > 255) {
        throw ModbusValidationError("单元 ID 必须在 0–255 之间");
    }
    if (pdu.isEmpty() || pdu.size() > MaxPduBytes) {
        throw ModbusValidationError("响应 PDU 长度非法");
    }
    QByteArray body;
    body.append(static_cast<char>(unitId));
    body.append(pdu);
    return appendCrc(body);
}

RtuFrame parseRtuFrame(const QByteArray &frame, int expectedUnitId)
{
    if (frame.size() < 4) {
        throw ModbusProtocolError(
            QStringLiteral("RTU 帧只有 %1 字节，至少 4 字节").arg(frame.size()).toStdString());
    }
    if (frame.size() > MaxRtuFrameBytes) {
        throw ModbusProtocolError(
            QStringLiteral("RTU 帧长度 %1 超过 %2 字节").arg(frame.size()).arg(MaxRtuFrameBytes).toStdString());
    }
    if (!crcValid(frame)) {
        throw ModbusProtocolError("RTU CRC 校验失败");
    }

    const int unitId = static_cast<quint8>(frame.at(0));
    if (expectedUnitId >= 0 && unitId != expectedUnitId) {
        throw ModbusProtocolError(
            QStringLiteral("响应单元 ID %1 与请求 %2 不一致").arg(unitId).arg(expectedUnitId).toStdString());
    }
    if (unitId == 0) {
        throw ModbusProtocolError("广播地址 0 不会产生响应");
    }
    const QByteArray pdu = frame.mid(1, frame.size() - 3);
    if (pdu.isEmpty()) {
        throw ModbusProtocolError("RTU 帧没有功能码");
    }
    const quint8 functionByte = static_cast<quint8>(pdu.at(0));
    if ((functionByte & 0x80) != 0) {
        if (pdu.size() != 2) {
            throw ModbusProtocolError(
                QStringLiteral("RTU 异常帧 PDU 应为 2 字节，实际 %1 字节").arg(pdu.size()).toStdString());
        }
    } else if (functionByte == 0x01 || functionByte == 0x02 || functionByte == 0x03
               || functionByte == 0x04) {
        if (pdu.size() < 2) {
            throw ModbusProtocolError("RTU 读响应缺少字节数");
        }
        const int byteCount = static_cast<quint8>(pdu.at(1));
        if (pdu.size() != 2 + byteCount) {
            throw ModbusProtocolError(
                QStringLiteral("RTU 读响应长度 %1 与字节数 %2 不一致")
                    .arg(pdu.size())
                    .arg(byteCount)
                    .toStdString());
        }
    } else if (functionByte == 0x05 || functionByte == 0x06 || functionByte == 0x0F
               || functionByte == 0x10) {
        if (pdu.size() != 5) {
            throw ModbusProtocolError(
                QStringLiteral("RTU 写响应 PDU 应为 5 字节，实际 %1 字节").arg(pdu.size()).toStdString());
        }
    } else {
        throw ModbusProtocolError(
            QStringLiteral("RTU 帧含不支持的响应功能码 0x%1")
                .arg(functionByte, 2, 16, QLatin1Char('0'))
                .toStdString());
    }

    RtuFrame parsed;
    parsed.unitId = unitId;
    parsed.pdu = pdu;
    return parsed;
}

ModbusResponse parseRtuResponse(const QByteArray &frame, const ModbusRequest &request)
{
    const RtuFrame parsed = parseRtuFrame(frame, request.unitId);
    return parseResponse(request, parsed.pdu);
}

void RtuStreamParser::append(const QByteArray &bytes)
{
    m_buffer.append(bytes);
    if (m_buffer.size() > MaxRtuBufferBytes) {
        const int excess = static_cast<int>(m_buffer.size()) - MaxRtuBufferBytes;
        m_buffer.remove(0, excess);
        m_droppedBytes += static_cast<quint64>(excess);
        ++m_invalidFrames;
    }
}

std::optional<QByteArray> RtuStreamParser::nextFrame()
{
    for (;;) {
        if (m_buffer.size() < 2) {
            return std::nullopt;
        }
        const quint8 functionByte = static_cast<quint8>(m_buffer.at(1));
        int need = 0;
        if ((functionByte & 0x80) != 0) {
            need = 5;
        } else if (functionByte == 0x01 || functionByte == 0x02 || functionByte == 0x03
                   || functionByte == 0x04) {
            if (m_buffer.size() < 3) {
                return std::nullopt;
            }
            const int byteCount = static_cast<quint8>(m_buffer.at(2));
            if (byteCount > MaxPduBytes - 2) {
                m_buffer.remove(0, 1);
                ++m_invalidFrames;
                continue;
            }
            need = 3 + byteCount + 2;
        } else if (functionByte == 0x05 || functionByte == 0x06 || functionByte == 0x0F
                   || functionByte == 0x10) {
            need = 8;
        } else {
            m_buffer.remove(0, 1);
            ++m_invalidFrames;
            continue;
        }

        if (need > MaxRtuFrameBytes) {
            m_buffer.remove(0, 1);
            ++m_invalidFrames;
            continue;
        }
        if (m_buffer.size() < need) {
            return std::nullopt;
        }
        const QByteArray candidate = m_buffer.left(need);
        if (!crcValid(candidate)) {
            m_buffer.remove(0, 1);
            ++m_invalidFrames;
            continue;
        }
        m_buffer.remove(0, need);
        return candidate;
    }
}

void RtuStreamParser::reset()
{
    m_buffer.clear();
    m_invalidFrames = 0;
    m_droppedBytes = 0;
}

} // namespace egt::modbus
