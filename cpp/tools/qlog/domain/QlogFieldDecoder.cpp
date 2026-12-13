#include "tools/qlog/domain/QlogFieldDecoder.h"

#include "tools/qlog/domain/QlogScanner.h"

#include <QtEndian>

#include <algorithm>
#include <cstring>

namespace egt::qlog {
namespace {

quint64 readUnsigned(const QByteArray &args, int offset, int width)
{
    if (width == 8) {
        return qFromLittleEndian<quint64>(reinterpret_cast<const uchar *>(args.constData() + offset));
    }
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(args.constData() + offset));
}

} // namespace

PayloadMismatch::PayloadMismatch(const QString &message)
    : std::runtime_error(message.toUtf8().constData())
{
}

QVector<Value> decodePayload(const QString &format, const QByteArray &args,
                             const ProtocolConfig &config)
{
    const QVector<FieldType> types = scanTypes(format, config.longBytes);
    QVector<Value> values;
    values.reserve(types.size());
    int position = 0;
    const int total = int(args.size());

    for (FieldType type : types) {
        if (type == FieldType::Str) {
            if (position >= total) {
                throw PayloadMismatch(QStringLiteral("参数区在偏移 %1 处缺少字符串长度字节")
                                          .arg(position));
            }
            const int length = int(static_cast<uchar>(args.at(position)));
            ++position;
            if (position + length > total) {
                throw PayloadMismatch(QStringLiteral("参数区在偏移 %1 处字符串需要 %2 字节，只剩 %3")
                                          .arg(position - 1)
                                          .arg(length)
                                          .arg(total - position));
            }
            Value value;
            value.type = FieldType::Str;
            value.text = QString::fromUtf8(args.constData() + position, length);
            values.append(value);
            position += length;
            continue;
        }

        const int width = fixedFieldWidth(type, config);
        if (position + width > total) {
            throw PayloadMismatch(QStringLiteral("参数区在偏移 %1 处需要 %2 字节（%3），只剩 %4")
                                      .arg(position)
                                      .arg(width)
                                      .arg(fieldTypeName(type))
                                      .arg(total - position));
        }

        Value value;
        value.type = type;
        switch (type) {
        case FieldType::I32:
            value.unsignedValue = readUnsigned(args, position, 4);
            value.signedValue = qint32(quint32(value.unsignedValue));
            break;
        case FieldType::U32:
            value.unsignedValue = readUnsigned(args, position, 4);
            break;
        case FieldType::I64:
            value.unsignedValue = readUnsigned(args, position, 8);
            value.signedValue = qint64(value.unsignedValue);
            break;
        case FieldType::U64:
            value.unsignedValue = readUnsigned(args, position, 8);
            break;
        case FieldType::F64: {
            const quint64 bits = readUnsigned(args, position, 8);
            std::memcpy(&value.realValue, &bits, sizeof(double));
            break;
        }
        case FieldType::Char:
            value.unsignedValue = readUnsigned(args, position, 4) & 0xFF;
            break;
        case FieldType::Ptr:
            value.unsignedValue = readUnsigned(args, position, config.ptrBytes);
            break;
        case FieldType::Str:
            break; // handled above
        }
        values.append(value);
        position += width;
    }

    if (position != total) {
        throw PayloadMismatch(QStringLiteral("参数区多出字节：格式串只消耗 %1 字节，实际 %2")
                                  .arg(position)
                                  .arg(total));
    }
    return values;
}

} // namespace egt::qlog
