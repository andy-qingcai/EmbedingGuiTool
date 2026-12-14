#include "tools/modbus/domain/mbap.h"

#include <algorithm>

namespace egt::modbus {
namespace {

quint16 readWord(const QByteArray &bytes, qsizetype offset)
{
    return static_cast<quint16>((static_cast<quint8>(bytes.at(offset)) << 8)
                                | static_cast<quint8>(bytes.at(offset + 1)));
}

void appendWord(QByteArray &bytes, quint16 value)
{
    bytes.append(static_cast<char>((value >> 8) & 0xFF));
    bytes.append(static_cast<char>(value & 0xFF));
}

} // namespace

QByteArray buildMbapFrame(quint16 transactionId, int unitId, const QByteArray &pdu)
{
    if (unitId < 0 || unitId > 255) {
        throw ModbusValidationError("单元 ID 必须在 0–255 之间");
    }
    if (pdu.isEmpty() || pdu.size() > MaxPduBytes) {
        throw ModbusValidationError(
            QStringLiteral("MBAP PDU 长度 %1 非法").arg(pdu.size()).toStdString());
    }

    QByteArray frame;
    frame.reserve(MbapHeaderBytes + pdu.size());
    appendWord(frame, transactionId);
    appendWord(frame, 0); // protocol id
    appendWord(frame, static_cast<quint16>(1 + pdu.size()));
    frame.append(static_cast<char>(unitId));
    frame.append(pdu);
    return frame;
}

MbapFrame parseMbapFrame(const QByteArray &frame)
{
    if (frame.size() < MbapHeaderBytes) {
        throw ModbusProtocolError(
            QStringLiteral("MBAP 帧只有 %1 字节，不足 7 字节头").arg(frame.size()).toStdString());
    }
    const quint16 transactionId = readWord(frame, 0);
    const quint16 protocolId = readWord(frame, 2);
    const int length = readWord(frame, 4);
    if (protocolId != 0) {
        throw ModbusProtocolError(
            QStringLiteral("MBAP 协议 ID 为 %1，只支持 0").arg(protocolId).toStdString());
    }
    if (length < 2 || length > MaxMbapPayloadBytes) {
        throw ModbusProtocolError(
            QStringLiteral("MBAP 长度字段 %1 超出 2–%2").arg(length).arg(MaxMbapPayloadBytes).toStdString());
    }
    const int total = 6 + length;
    if (frame.size() != total) {
        throw ModbusProtocolError(
            QStringLiteral("MBAP 帧长度 %1 与长度字段 %2 不一致").arg(frame.size()).arg(total).toStdString());
    }

    MbapFrame parsed;
    parsed.transactionId = transactionId;
    parsed.protocolId = protocolId;
    parsed.unitId = static_cast<quint8>(frame.at(6));
    parsed.pdu = frame.mid(7);
    parsed.rawFrame = frame;
    if (parsed.pdu.isEmpty()) {
        throw ModbusProtocolError("MBAP PDU 为空");
    }
    return parsed;
}

void MbapStreamParser::append(const QByteArray &bytes)
{
    m_buffer.append(bytes);
    if (m_buffer.size() > MaxMbapBufferBytes) {
        const int excess = static_cast<int>(m_buffer.size()) - MaxMbapBufferBytes;
        m_buffer.remove(0, excess);
        m_droppedBytes += static_cast<quint64>(excess);
    }
}

std::optional<MbapFrame> MbapStreamParser::next()
{
    if (m_buffer.size() < 6) {
        return std::nullopt;
    }
    const quint16 protocolId = readWord(m_buffer, 2);
    const int length = readWord(m_buffer, 4);
    if (protocolId != 0) {
        throw ModbusProtocolError(
            QStringLiteral("MBAP 协议 ID 为 %1，只支持 0").arg(protocolId).toStdString());
    }
    if (length < 2 || length > MaxMbapPayloadBytes) {
        throw ModbusProtocolError(
            QStringLiteral("MBAP 长度字段 %1 超出 2–%2").arg(length).arg(MaxMbapPayloadBytes).toStdString());
    }
    const int total = 6 + length;
    if (m_buffer.size() < total) {
        return std::nullopt;
    }
    const QByteArray candidate = m_buffer.left(total);
    m_buffer.remove(0, total);
    return parseMbapFrame(candidate);
}

void MbapStreamParser::reset()
{
    m_buffer.clear();
    m_droppedBytes = 0;
}

} // namespace egt::modbus
