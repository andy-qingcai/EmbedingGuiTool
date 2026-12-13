#include "tools/tsprof/domain/protocol.h"

#include <QByteArray>

namespace egt::tsprof {

bool isTickType(RecordType type)
{
    switch (type) {
    case RecordType::Instant:
    case RecordType::Begin:
    case RecordType::End:
    case RecordType::Drop:
        return true;
    case RecordType::DropCount:
    case RecordType::Seq:
        return false;
    }
    return false;
}

QString recordTypeName(RecordType type)
{
    switch (type) {
    case RecordType::Instant:
        return QStringLiteral("INSTANT");
    case RecordType::Begin:
        return QStringLiteral("BEGIN");
    case RecordType::End:
        return QStringLiteral("END");
    case RecordType::Drop:
        return QStringLiteral("DROP");
    case RecordType::DropCount:
        return QStringLiteral("DROPCNT");
    case RecordType::Seq:
        return QStringLiteral("SEQ");
    }
    return QStringLiteral("RESERVED");
}

QString recordTypeLabel(RecordType type)
{
    switch (type) {
    case RecordType::Instant:
        return QStringLiteral("即时");
    case RecordType::Begin:
        return QStringLiteral("开始");
    case RecordType::End:
        return QStringLiteral("结束");
    case RecordType::Drop:
        return QStringLiteral("丢弃");
    case RecordType::DropCount:
        return QStringLiteral("丢弃计数");
    case RecordType::Seq:
        return QStringLiteral("序号");
    }
    return QStringLiteral("保留");
}

QString channelKindLabel(quint8 kind)
{
    const bool instant = (kind & kKindInstant) != 0;
    const bool span = (kind & kKindSpan) != 0;
    if (instant && span) {
        return QStringLiteral("即时+区间");
    }
    if (instant) {
        return QStringLiteral("即时");
    }
    if (span) {
        return QStringLiteral("区间");
    }
    return QStringLiteral("未声明");
}

quint32 readU32Le(const QByteArray &data, qsizetype pos)
{
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData() + pos);
    return quint32(bytes[0]) | (quint32(bytes[1]) << 8) | (quint32(bytes[2]) << 16)
        | (quint32(bytes[3]) << 24);
}

QByteArray encodeFrame(RecordType type, quint8 channel, quint32 payload)
{
    QByteArray out(kFrameBytes, Qt::Uninitialized);
    out[0] = char((quint8(type) << 5) | (channel & 0x1Fu));
    out[1] = char(payload & 0xFFu);
    out[2] = char((payload >> 8) & 0xFFu);
    out[3] = char((payload >> 16) & 0xFFu);
    out[4] = char((payload >> 24) & 0xFFu);
    return out;
}

} // namespace egt::tsprof
