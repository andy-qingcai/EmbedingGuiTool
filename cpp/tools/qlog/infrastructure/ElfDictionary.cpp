#include "tools/qlog/infrastructure/ElfDictionary.h"

#include <QFile>
#include <QVector>

#include <algorithm>

namespace egt::qlog {
namespace {

constexpr quint32 kShtProgbits = 1;
constexpr quint32 kShtSymtab = 2;
constexpr quint32 kShtNobits = 8;
constexpr quint8 kSttObject = 1;
constexpr quint16 kShnXindex = 0xFFFF;
constexpr int kMaxSections = 100000;
constexpr int kMaxSymbols = 4000000;
constexpr int kMaxStringBytes = 1 << 16;

struct Section {
    quint32 nameOffset = 0;
    QString name;
    quint32 type = 0;
    quint64 address = 0;
    quint64 offset = 0;
    quint64 size = 0;
    quint32 link = 0;
    quint64 entrySize = 0;
};

quint16 readU16(const QByteArray &data, quint64 offset)
{
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData() + offset);
    return quint16(bytes[0] | (bytes[1] << 8));
}

quint32 readU32(const QByteArray &data, quint64 offset)
{
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData() + offset);
    return quint32(bytes[0]) | (quint32(bytes[1]) << 8) | (quint32(bytes[2]) << 16)
        | (quint32(bytes[3]) << 24);
}

quint64 readU64(const QByteArray &data, quint64 offset)
{
    quint64 value = 0;
    for (int index = 7; index >= 0; --index) {
        value = (value << 8) | quint64(static_cast<uchar>(data.at(int(offset) + index)));
    }
    return value;
}

bool hasRange(const QByteArray &data, quint64 offset, quint64 length)
{
    return offset <= quint64(data.size()) && length <= quint64(data.size()) - offset;
}

QString cString(const QByteArray &table, quint32 offset)
{
    if (quint64(offset) >= quint64(table.size())) {
        return {};
    }
    const int start = int(offset);
    int end = table.indexOf('\0', start);
    if (end < 0) {
        end = int(table.size());
    }
    return QString::fromUtf8(table.constData() + start, end - start);
}

/// NUL-terminated bytes of a symbol; empty when unreadable.
QByteArray symbolBytes(const QByteArray &data, const Section &section, quint64 fileOffset,
                       quint64 size)
{
    if (size == 0 || size > quint64(kMaxStringBytes)) {
        return {};
    }
    if (section.size < fileOffset || size > section.size - fileOffset) {
        return {};
    }
    const quint64 start = section.offset + fileOffset;
    if (!hasRange(data, start, size)) {
        return {};
    }
    QByteArray raw = data.mid(int(start), int(size));
    const int nul = raw.indexOf('\0');
    if (nul >= 0) {
        raw.truncate(nul);
    }
    return raw;
}

QString elfTypeName(quint16 type)
{
    switch (type) {
    case 0:
        return QStringLiteral("ET_NONE");
    case 1:
        return QStringLiteral("ET_REL");
    case 2:
        return QStringLiteral("ET_EXEC");
    case 3:
        return QStringLiteral("ET_DYN");
    case 4:
        return QStringLiteral("ET_CORE");
    default:
        return QStringLiteral("ET_%1").arg(type);
    }
}

} // namespace

ElfDictionaryResult loadElfDictionary(const QByteArray &data)
{
    ElfDictionaryResult result;
    if (data.size() < 16) {
        result.error = QStringLiteral("ELF 文件太短");
        return result;
    }
    if (static_cast<uchar>(data.at(0)) != 0x7F || data.at(1) != 'E' || data.at(2) != 'L'
        || data.at(3) != 'F') {
        result.error = QStringLiteral("不是 ELF 文件（魔数不对）");
        return result;
    }
    const int elfClass = int(static_cast<uchar>(data.at(4)));
    if (elfClass != 1 && elfClass != 2) {
        result.error = QStringLiteral("未知的 ELF 类别：%1").arg(elfClass);
        return result;
    }
    const int elfData = int(static_cast<uchar>(data.at(5)));
    if (elfData != 1) {
        result.error = QStringLiteral("只支持小端（LSB）ELF");
        return result;
    }
    const bool is64 = elfClass == 2;
    const int headerSize = is64 ? 64 : 52;
    if (data.size() < headerSize) {
        result.error = QStringLiteral("ELF 头不完整");
        return result;
    }

    const quint16 eType = readU16(data, 16);
    result.elfType = elfTypeName(eType);
    const quint64 shoff = is64 ? readU64(data, 40) : readU32(data, 32);
    const quint64 shentsize = is64 ? readU16(data, 58) : readU16(data, 46);
    const quint64 shnum = is64 ? readU16(data, 60) : readU16(data, 48);
    const quint64 shstrndx = is64 ? readU16(data, 62) : readU16(data, 50);
    const quint64 expectedEntry = is64 ? 64 : 40;
    if (shoff == 0) {
        // No section header table: nothing to read, but not a parse error.
        result.ok = true;
        result.source = QStringLiteral("none");
        return result;
    }
    if (shentsize < expectedEntry || !hasRange(data, shoff, expectedEntry)) {
        result.error = QStringLiteral("节头表项大小或位置非法");
        return result;
    }

    const auto sectionAt = [&data, is64](quint64 offset) {
        Section section;
        section.nameOffset = readU32(data, offset);
        section.type = readU32(data, offset + 4);
        if (is64) {
            section.address = readU64(data, offset + 16);
            section.offset = readU64(data, offset + 24);
            section.size = readU64(data, offset + 32);
            section.link = readU32(data, offset + 40);
            section.entrySize = readU64(data, offset + 56);
        } else {
            section.address = readU32(data, offset + 12);
            section.offset = readU32(data, offset + 16);
            section.size = readU32(data, offset + 20);
            section.link = readU32(data, offset + 24);
            section.entrySize = readU32(data, offset + 36);
        }
        return section;
    };

    const Section zero = sectionAt(shoff);
    const quint64 count = shnum == 0 ? zero.size : shnum;
    if (count == 0) {
        result.ok = true;
        result.source = QStringLiteral("none");
        return result;
    }
    if (count > quint64(kMaxSections)) {
        result.error = QStringLiteral("节头表项数异常：%1").arg(count);
        return result;
    }
    if (shoff > quint64(data.size()) || count * shentsize > quint64(data.size()) - shoff) {
        result.error = QStringLiteral("节头表超出文件范围");
        return result;
    }

    quint64 namesIndex = shstrndx == kShnXindex ? zero.link : shstrndx;
    QVector<Section> sections;
    sections.reserve(int(count));
    for (quint64 index = 0; index < count; ++index) {
        sections.append(sectionAt(shoff + index * shentsize));
    }

    QByteArray sectionNames;
    if (namesIndex > 0 && namesIndex < count) {
        const Section &nameSection = sections.at(int(namesIndex));
        if (nameSection.type != kShtNobits && nameSection.size > 0
            && hasRange(data, nameSection.offset, nameSection.size)) {
            sectionNames = data.mid(int(nameSection.offset), int(nameSection.size));
        }
    }
    for (int index = 0; index < sections.size(); ++index) {
        sections[index].name = index == 0
            ? QString()
            : cString(sectionNames, sections.at(index).nameOffset);
    }

    // ---- symbol table --------------------------------------------------------
    const quint64 expectedSymbol = is64 ? 24 : 16;
    for (const Section &table : sections) {
        if (table.type != kShtSymtab || table.size == 0) {
            continue;
        }
        if (!hasRange(data, table.offset, table.size)) {
            continue;
        }
        if (table.link == 0 || quint64(table.link) >= quint64(sections.size())) {
            continue;
        }
        const Section &strings = sections.at(int(table.link));
        if (strings.type == kShtNobits || strings.size == 0
            || !hasRange(data, strings.offset, strings.size)) {
            continue;
        }
        const QByteArray stringTable = data.mid(int(strings.offset), int(strings.size));
        const quint64 entrySize =
            table.entrySize >= expectedSymbol ? table.entrySize : expectedSymbol;
        quint64 symbolCount = table.size / entrySize;
        symbolCount = std::min<quint64>(symbolCount, quint64(kMaxSymbols));
        for (quint64 index = 0; index < symbolCount; ++index) {
            const quint64 base = table.offset + index * entrySize;
            const quint32 nameOffset = readU32(data, base);
            quint8 info = 0;
            quint16 shndx = 0;
            quint64 value = 0;
            quint64 size = 0;
            if (is64) {
                info = quint8(static_cast<uchar>(data.at(int(base) + 4)));
                shndx = readU16(data, base + 6);
                value = readU64(data, base + 8);
                size = readU64(data, base + 16);
            } else {
                value = readU32(data, base + 4);
                size = readU32(data, base + 8);
                info = quint8(static_cast<uchar>(data.at(int(base) + 12)));
                shndx = readU16(data, base + 14);
            }
            if ((info & 0x0F) != kSttObject || size == 0) {
                continue;
            }
            if (quint64(nameOffset) >= quint64(stringTable.size())) {
                continue;
            }
            const int nameStart = int(nameOffset);
            if (stringTable.mid(nameStart, 6) != QByteArrayLiteral("qlog_s")) {
                continue;
            }
            if (quint64(shndx) >= quint64(sections.size())) {
                continue; // SHN_ABS / SHN_COMMON / SHN_UNDEF
            }
            const Section &section = sections.at(int(shndx));
            if (section.type != kShtProgbits) {
                continue;
            }
            quint64 fileOffset = 0;
            if (eType == 1) {
                fileOffset = value; // ET_REL: st_value is the section offset
            } else {
                if (value < section.address) {
                    continue;
                }
                fileOffset = value - section.address;
            }
            const QByteArray raw = symbolBytes(data, section, fileOffset, size);
            if (raw.isEmpty()) {
                continue;
            }
            const QString text = QString::fromUtf8(raw);
            if (text.isEmpty()) {
                continue;
            }
            if (eType == 1) {
                result.dictionary.insertIfAbsent(
                    quint32((section.address + value) & 0xFFFFFFFFu), text);
                result.dictionary.insertIfAbsent(quint32(value & 0xFFFFFFFFu), text);
            } else {
                result.dictionary.insertIfAbsent(quint32(value & 0xFFFFFFFFu), text);
            }
            ++result.symbolCount;
        }
    }

    // ---- blind `.qlog_str` scan (only when the symbol table found nothing) ---
    if (result.symbolCount == 0) {
        for (const Section &section : sections) {
            if (section.name != QLatin1String(".qlog_str") || section.type != kShtProgbits
                || section.size == 0 || !hasRange(data, section.offset, section.size)) {
                continue;
            }
            const QByteArray raw = data.mid(int(section.offset), int(section.size));
            int offset = 0;
            while (offset <= raw.size()) {
                int end = raw.indexOf('\0', offset);
                if (end < 0) {
                    end = int(raw.size());
                }
                const int length = end - offset;
                const quint32 address = quint32((section.address + quint64(offset)) & 0xFFFFFFFFu);
                if (length > 0) {
                    const QString text = QString::fromUtf8(raw.constData() + offset, length);
                    if (!text.isEmpty() && !result.dictionary.contains(address)) {
                        result.dictionary.insert(address, text);
                        ++result.blindCount;
                    }
                }
                offset = end + 1;
            }
            break;
        }
    }

    result.ok = true;
    result.source = result.symbolCount > 0
        ? QStringLiteral("symtab")
        : (result.blindCount > 0 ? QStringLiteral("section") : QStringLiteral("none"));
    return result;
}

} // namespace egt::qlog
