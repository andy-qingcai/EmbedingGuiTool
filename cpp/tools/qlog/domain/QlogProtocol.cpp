#include "tools/qlog/domain/QlogProtocol.h"

#include <QtEndian>

#include <algorithm>

namespace egt::qlog {

QString severityName(Severity severity)
{
    switch (severity) {
    case Severity::Error:
        return QStringLiteral("ERROR");
    case Severity::Warn:
        return QStringLiteral("WARN");
    case Severity::Info:
        return QStringLiteral("INFO");
    case Severity::Debug:
        return QStringLiteral("DEBUG");
    }
    return QStringLiteral("SEV%1").arg(int(severity));
}

std::optional<Severity> severityFromInt(int value)
{
    if (value < 0 || value >= kSeverityCount) {
        return std::nullopt;
    }
    return static_cast<Severity>(value);
}

QString fieldTypeName(FieldType type)
{
    switch (type) {
    case FieldType::I32:
        return QStringLiteral("i32");
    case FieldType::U32:
        return QStringLiteral("u32");
    case FieldType::I64:
        return QStringLiteral("i64");
    case FieldType::U64:
        return QStringLiteral("u64");
    case FieldType::F64:
        return QStringLiteral("f64");
    case FieldType::Str:
        return QStringLiteral("str");
    case FieldType::Char:
        return QStringLiteral("char");
    case FieldType::Ptr:
        return QStringLiteral("ptr");
    }
    return QStringLiteral("unknown");
}

bool operator==(const ProtocolConfig &left, const ProtocolConfig &right)
{
    return left.timestamp == right.timestamp && left.tsBytes == right.tsBytes
        && left.longBytes == right.longBytes && left.ptrBytes == right.ptrBytes;
}

QString configError(const ProtocolConfig &config)
{
    if (config.tsBytes != 1 && config.tsBytes != 2 && config.tsBytes != 4
        && config.tsBytes != 8) {
        return QStringLiteral("时间戳宽度只能是 1/2/4/8 字节（当前 %1）").arg(config.tsBytes);
    }
    if (config.longBytes != 4 && config.longBytes != 8) {
        return QStringLiteral("long 宽度只能是 4/8 字节（当前 %1）").arg(config.longBytes);
    }
    if (config.ptrBytes != 4 && config.ptrBytes != 8) {
        return QStringLiteral("指针宽度只能是 4/8 字节（当前 %1）").arg(config.ptrBytes);
    }
    return {};
}

ProtocolError::ProtocolError(const QString &message)
    : std::runtime_error(message.toUtf8().constData())
{
}

quint16 crc16(const QByteArray &data, quint16 crc)
{
    for (unsigned char byte : data) {
        crc ^= quint16(byte) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000) != 0) {
                crc = quint16((crc << 1) ^ 0x1021);
            } else {
                crc = quint16(crc << 1);
            }
        }
    }
    return crc;
}

QByteArray encodeHdr(Severity severity, int payloadLength)
{
    const int value = int(severity);
    if (value < 0 || value >= kSeverityCount) {
        throw ProtocolError(QStringLiteral("严重级别超出范围：%1").arg(value));
    }
    if (payloadLength < 0 || payloadLength > kPayloadMax) {
        throw ProtocolError(QStringLiteral("载荷长度超出范围：%1").arg(payloadLength));
    }
    QByteArray out;
    if (payloadLength < kLen0Ext) {
        out.resize(1);
        out[0] = char((value << kSevShift) | payloadLength);
        return out;
    }
    out.resize(2);
    out[0] = char((value << kSevShift) | kLen0Ext);
    out[1] = char(payloadLength & 0xFF);
    return out;
}

QByteArray encodeFrame(Severity severity, quint32 stringId, const QByteArray &args,
                       std::optional<quint64> timestamp, const ProtocolConfig &config)
{
    const QString error = configError(config);
    if (!error.isEmpty()) {
        throw ProtocolError(error);
    }
    QByteArray payload;
    payload.reserve(kIdSize + args.size() + config.tsBytes);
    QByteArray idBytes(kIdSize, '\0');
    qToLittleEndian<quint32>(stringId, reinterpret_cast<uchar *>(idBytes.data()));
    payload.append(idBytes);
    payload.append(args);
    if (config.timestamp) {
        quint64 value = timestamp.value_or(0);
        if (config.tsBytes < 8) {
            value &= (quint64(1) << (8 * config.tsBytes)) - 1;
        }
        const quint64 encoded = qToLittleEndian<quint64>(value);
        payload.append(reinterpret_cast<const char *>(&encoded), config.tsBytes);
    }
    if (payload.size() > kPayloadMax) {
        throw ProtocolError(QStringLiteral("载荷太大：%1 字节（上限 %2）")
                                .arg(payload.size())
                                .arg(kPayloadMax));
    }
    QByteArray frame;
    frame.reserve(kSyncSize + 2 + payload.size() + kCrcSize);
    frame.append(char(kSync0));
    frame.append(char(kSync1));
    frame.append(encodeHdr(severity, payload.size()));
    frame.append(payload);
    const quint16 crc = crc16(frame.mid(kSyncSize));
    QByteArray crcBytes(kCrcSize, '\0');
    qToLittleEndian<quint16>(crc, reinterpret_cast<uchar *>(crcBytes.data()));
    frame.append(crcBytes);
    return frame;
}

} // namespace egt::qlog
