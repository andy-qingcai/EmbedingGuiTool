#include "tools/fwmerge/domain/intel_hex.h"

#include "tools/fwmerge/domain/errors.h"

#include <QString>

#include <algorithm>

namespace egt::fwmerge {
namespace {

constexpr quint64 kAddressSpace = quint64(1) << 32;

QString hexByteText(quint8 value)
{
    return QString::number(value, 16).toUpper().rightJustified(2, QLatin1Char('0'));
}

int nibble(char character)
{
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    return -1;
}

void appendHexByte(QByteArray &out, quint8 value)
{
    static const char digits[] = "0123456789ABCDEF";
    out.append(digits[(value >> 4) & 0x0F]);
    out.append(digits[value & 0x0F]);
}

void appendRecord(QByteArray &out, quint8 count, quint16 address, quint8 type,
                  const QByteArray &data)
{
    out.append(':');
    appendHexByte(out, count);
    appendHexByte(out, quint8(address >> 8));
    appendHexByte(out, quint8(address & 0xFF));
    appendHexByte(out, type);

    quint8 sum = quint8(count);
    sum = quint8(sum + quint8(address >> 8));
    sum = quint8(sum + quint8(address & 0xFF));
    sum = quint8(sum + type);
    for (const char byte : data) {
        appendHexByte(out, quint8(uchar(byte)));
        sum = quint8(sum + quint8(uchar(byte)));
    }
    appendHexByte(out, quint8(quint16(0x100) - quint16(sum)));
    out.append("\r\n");
}

} // namespace

HexParseResult parseIntelHex(const QByteArray &text, const HexParseOptions &options)
{
    if (text.trimmed().isEmpty()) {
        throw HexError(QStringLiteral("文件为空，不是 Intel HEX 文本"));
    }

    HexParseResult result;
    quint32 base = 0;
    bool eofSeen = false;

    int position = 0;
    int lineNumber = 0;
    while (position < text.size()) {
        const int newline = text.indexOf('\n', position);
        QByteArray raw;
        if (newline < 0) {
            raw = text.mid(position);
            position = text.size();
        } else {
            raw = text.mid(position, newline - position);
            position = newline + 1;
        }
        ++lineNumber;

        if (lineNumber == 1 && raw.startsWith("\xEF\xBB\xBF")) {
            raw.remove(0, 3);
        }
        const QByteArray line = raw.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        if (eofSeen) {
            throw HexError(QStringLiteral("EOF 记录之后还有内容"), lineNumber);
        }
        if (!line.startsWith(':')) {
            throw HexError(QStringLiteral("记录必须以 ':' 开头"), lineNumber);
        }

        ++result.records;
        if (result.records > options.maxRecords) {
            throw HexError(QStringLiteral("记录过多：超过 %1 条上限").arg(options.maxRecords),
                           lineNumber);
        }

        const QByteArray digits = line.mid(1);
        if (digits.isEmpty() || digits.size() % 2 != 0) {
            throw HexError(QStringLiteral("记录必须是偶数个十六进制字符"), lineNumber);
        }
        QByteArray record;
        record.reserve(digits.size() / 2);
        for (qsizetype index = 0; index < digits.size(); index += 2) {
            const int high = nibble(digits.at(index));
            const int low = nibble(digits.at(index + 1));
            if (high < 0 || low < 0) {
                throw HexError(QStringLiteral("记录包含非十六进制字符"), lineNumber);
            }
            record.append(char((high << 4) | low));
        }
        if (record.size() < 5) {
            throw HexError(QStringLiteral("记录过短（至少 5 字节）"), lineNumber);
        }

        const quint8 count = quint8(uchar(record.at(0)));
        if (record.size() != 5 + int(count)) {
            throw HexError(QStringLiteral("记录长度不匹配：字节数字段为 %1，实际为 %2")
                               .arg(int(count))
                               .arg(record.size() - 5),
                           lineNumber);
        }

        quint8 sum = 0;
        for (const char byte : record) {
            sum = quint8(sum + quint8(uchar(byte)));
        }
        if (sum != 0) {
            quint8 partial = 0;
            for (qsizetype index = 0; index + 1 < record.size(); ++index) {
                partial = quint8(partial + quint8(uchar(record.at(index))));
            }
            const quint8 expected = quint8(quint16(0x100) - quint16(partial));
            throw HexError(QStringLiteral("校验和错误（期望 0x%1）").arg(hexByteText(expected)),
                           lineNumber);
        }

        const quint16 address = quint16((quint16(uchar(record.at(1))) << 8)
                                        | quint16(uchar(record.at(2))));
        const quint8 type = quint8(uchar(record.at(3)));

        if (type == 0x00) {
            const quint64 fullAddress = quint64(base) + quint64(address);
            if (fullAddress + quint64(count) > kAddressSpace) {
                throw HexError(QStringLiteral("数据地址超出 32 位地址范围"), lineNumber);
            }
            try {
                result.image.insert(quint32(fullAddress), record.mid(4, int(count)));
            } catch (const ImageError &error) {
                throw HexError(error.message(), lineNumber);
            }
            if (result.image.byteCount() > options.maxImageBytes) {
                throw HexError(QStringLiteral("镜像超过 %1 字节上限").arg(options.maxImageBytes),
                               lineNumber);
            }
            ++result.dataRecords;
            continue;
        }

        if (type == 0x01) {
            if (count != 0 || address != 0) {
                throw HexError(QStringLiteral("EOF 记录必须为空且地址为 0"), lineNumber);
            }
            eofSeen = true;
            continue;
        }

        if (type == 0x02 || type == 0x04) {
            if (count != 2 || address != 0) {
                throw HexError(QStringLiteral("扩展地址记录必须包含 2 字节数据且地址为 0"),
                               lineNumber);
            }
            const quint32 value = (quint32(uchar(record.at(4))) << 8)
                                  | quint32(uchar(record.at(5)));
            base = type == 0x02 ? (value << 4) : (value << 16);
            continue;
        }

        throw HexError(QStringLiteral("不支持的记录类型 0x%1（仅支持 00/01/02/04）")
                           .arg(hexByteText(type)),
                       lineNumber);
    }

    if (!eofSeen) {
        throw HexError(QStringLiteral("缺少 EOF 记录（:00000001FF）"));
    }
    return result;
}

QByteArray toIntelHex(const SparseImage &image)
{
    QByteArray out;
    quint32 currentUpper = 0;
    for (const ImageRange &range : image.ranges()) {
        qsizetype offset = 0;
        while (offset < range.data.size()) {
            const quint64 address = quint64(range.address) + quint64(offset);
            const quint32 upper = quint32(address >> 16);
            if (upper != currentUpper) {
                QByteArray extended;
                extended.append(char((upper >> 8) & 0xFF));
                extended.append(char(upper & 0xFF));
                appendRecord(out, 2, 0, 0x04, extended);
                currentUpper = upper;
            }
            const int roomInPage = 0x10000 - int(address & 0xFFFF);
            const int remaining = int(range.data.size() - offset);
            const int take = std::min(16, std::min(roomInPage, remaining));
            appendRecord(out, quint8(take), quint16(address & 0xFFFF), 0x00,
                         range.data.mid(offset, take));
            offset += take;
        }
    }
    appendRecord(out, 0, 0, 0x01, QByteArray());
    return out;
}

} // namespace egt::fwmerge
