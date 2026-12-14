#include "domain/ElfSymbols.h"

#include <QStringLiteral>

#include <algorithm>
#include <optional>

namespace egt::debug {

namespace {

constexpr quint8 kClass32 = 1;
constexpr quint8 kClass64 = 2;
constexpr quint8 kDataLittleEndian = 1;

constexpr quint32 kShtSymtab = 2;
constexpr quint32 kShtNobits = 8;
constexpr quint32 kShtDynsym = 11;

constexpr quint32 kShnUndef = 0;
constexpr quint32 kShnAbs = 0xFFF1;
constexpr quint32 kShnCommon = 0xFFF2;

bool rangeFits(quint64 offset, quint64 length, qsizetype total)
{
    if (offset > static_cast<quint64>(total)) {
        return false;
    }
    return length <= static_cast<quint64>(total) - offset;
}

quint64 readLittle(const QByteArray &data, quint64 offset, int bytes)
{
    quint64 value = 0;
    for (int index = bytes - 1; index >= 0; --index) {
        value = (value << 8) | static_cast<quint8>(data.at(static_cast<qsizetype>(offset)
                                                          + index));
    }
    return value;
}

ElfSymbolTable failed(QString message)
{
    ElfSymbolTable table;
    table.error = std::move(message);
    return table;
}

struct SectionHeader {
    quint32 type = 0;
    quint64 offset = 0;
    quint64 size = 0;
    quint32 link = 0;
    quint64 entsize = 0;
};

struct Image {
    const QByteArray &data;
    bool is64 = false;
    quint64 sectionOffset = 0;
    quint64 sectionEntrySize = 0;
    quint64 sectionCount = 0;

    bool contains(quint64 offset, quint64 length) const
    {
        return rangeFits(offset, length, data.size());
    }

    std::optional<SectionHeader> section(quint64 index) const
    {
        if (index >= sectionCount) {
            return std::nullopt;
        }
        const quint64 entry = sectionOffset + index * sectionEntrySize;
        if (!contains(entry, sectionEntrySize)) {
            return std::nullopt;
        }
        SectionHeader header;
        if (is64) {
            header.type = static_cast<quint32>(readLittle(data, entry + 4, 4));
            header.offset = readLittle(data, entry + 24, 8);
            header.size = readLittle(data, entry + 32, 8);
            header.link = static_cast<quint32>(readLittle(data, entry + 40, 4));
            header.entsize = readLittle(data, entry + 56, 8);
        } else {
            header.type = static_cast<quint32>(readLittle(data, entry + 4, 4));
            header.offset = readLittle(data, entry + 16, 4);
            header.size = readLittle(data, entry + 20, 4);
            header.link = static_cast<quint32>(readLittle(data, entry + 24, 4));
            header.entsize = readLittle(data, entry + 36, 4);
        }
        return header;
    }
};

/// Read a NUL-terminated string from ``strtab``. A missing NUL is bounded by
/// MaxElfSymbolNameBytes and reported through ``truncated``.
QString readSymbolName(const QByteArray &data, const SectionHeader &strtab, quint64 nameOffset,
                       bool *truncated)
{
    if (nameOffset == 0 || nameOffset >= strtab.size) {
        return {};
    }
    const quint64 available = strtab.size - nameOffset;
    const quint64 wanted =
        std::min<quint64>(available, static_cast<quint64>(MaxElfSymbolNameBytes));
    const QByteArray bytes =
        data.mid(static_cast<qsizetype>(strtab.offset + nameOffset), static_cast<qsizetype>(wanted));
    const qsizetype nul = bytes.indexOf('\0');
    if (nul >= 0) {
        return QString::fromUtf8(bytes.left(nul));
    }
    if (truncated != nullptr) {
        *truncated = true;
    }
    return QString::fromUtf8(bytes);
}

} // namespace

bool ElfSymbol::functionLike() const
{
    return type == static_cast<quint8>(ElfSymbolType::Func)
        || type == static_cast<quint8>(ElfSymbolType::Notype);
}

bool ElfSymbol::defined() const
{
    return sectionIndex != kShnUndef && sectionIndex != kShnAbs
        && sectionIndex != kShnCommon;
}

const ElfSymbol *ElfSymbolTable::findSymbolByName(const QString &name) const
{
    if (name.isEmpty()) {
        return nullptr;
    }
    const ElfSymbol *undefined = nullptr;
    for (const ElfSymbol &symbol : symbols) {
        if (symbol.name != name) {
            continue;
        }
        if (symbol.defined()) {
            return &symbol;
        }
        if (undefined == nullptr) {
            undefined = &symbol;
        }
    }
    return undefined;
}

const ElfSymbol *ElfSymbolTable::functionAt(quint64 address) const
{
    const quint64 target = normalizeCodeAddress(address);
    const ElfSymbol *best = nullptr;
    quint64 bestStart = 0;
    for (const ElfSymbol &symbol : symbols) {
        if (!symbol.functionLike() || symbol.name.isEmpty() || !symbol.defined()) {
            continue;
        }
        const quint64 start = symbol.address();
        if (start > target) {
            continue;
        }
        if (best == nullptr || start > bestStart
            || (start == bestStart && symbol.size > best->size)
            || (start == bestStart && symbol.size == best->size
                && symbol.type == static_cast<quint8>(ElfSymbolType::Func)
                && best->type != static_cast<quint8>(ElfSymbolType::Func))) {
            best = &symbol;
            bestStart = start;
        }
    }
    if (best == nullptr) {
        return nullptr;
    }

    quint64 end = 0;
    if (best->size > 0) {
        end = best->size > 0xFFFFFFFFFFFFFFFFULL - bestStart
            ? 0xFFFFFFFFFFFFFFFFULL
            : bestStart + best->size;
    } else {
        end = 0xFFFFFFFFFFFFFFFFULL;
        for (const ElfSymbol &symbol : symbols) {
            if (!symbol.functionLike() || symbol.name.isEmpty() || !symbol.defined()) {
                continue;
            }
            const quint64 start = symbol.address();
            if (start > bestStart && start < end) {
                end = start;
            }
        }
    }
    return target < end ? best : nullptr;
}

ElfSymbolTable parseElfSymbols(const QByteArray &data)
{
    if (data.size() < 16) {
        return failed(QStringLiteral("文件太短（%1 字节），不是 ELF 映像").arg(data.size()));
    }
    if (static_cast<quint8>(data.at(0)) != 0x7F || data.at(1) != 'E' || data.at(2) != 'L'
        || data.at(3) != 'F') {
        return failed(QStringLiteral("文件头不是 ELF 魔数（\\x7fELF）"));
    }
    const quint8 elfClass = static_cast<quint8>(data.at(4));
    if (elfClass != kClass32 && elfClass != kClass64) {
        return failed(QStringLiteral("不支持的 ELF 类型：EI_CLASS=%1（只支持 32/64 位）")
                          .arg(elfClass));
    }
    const quint8 encoding = static_cast<quint8>(data.at(5));
    if (encoding != kDataLittleEndian) {
        return failed(QStringLiteral("只支持小端 ELF：EI_DATA=%1").arg(encoding));
    }

    Image image{data};
    image.is64 = elfClass == kClass64;
    const quint64 headerSize = image.is64 ? 64 : 52;
    if (!image.contains(0, headerSize)) {
        return failed(QStringLiteral("ELF 文件头被截断：需要 %1 字节，实际 %2")
                          .arg(headerSize)
                          .arg(data.size()));
    }

    image.sectionOffset = image.is64 ? readLittle(data, 40, 8) : readLittle(data, 32, 4);
    image.sectionEntrySize = image.is64 ? readLittle(data, 58, 2) : readLittle(data, 46, 2);
    image.sectionCount = image.is64 ? readLittle(data, 60, 2) : readLittle(data, 48, 2);
    const quint64 requiredEntrySize = image.is64 ? 64 : 40;
    if (image.sectionOffset == 0) {
        return failed(QStringLiteral("ELF 没有节区头表（e_shoff=0）"));
    }
    if (image.sectionEntrySize < requiredEntrySize) {
        return failed(QStringLiteral("节区头大小异常：e_shentsize=%1，至少需要 %2")
                          .arg(image.sectionEntrySize)
                          .arg(requiredEntrySize));
    }
    if (!image.contains(image.sectionOffset, image.sectionEntrySize)) {
        return failed(QStringLiteral("节区头表越出文件范围"));
    }

    // Extended numbering: e_shnum == 0 stores the real count in section 0's
    // sh_size; a huge e_shstrndx is comparable but not needed here.
    if (image.sectionCount == 0) {
        const quint64 sectionZero = image.sectionOffset;
        image.sectionCount = image.is64 ? readLittle(data, sectionZero + 32, 8)
                                        : readLittle(data, sectionZero + 20, 4);
    }
    if (image.sectionCount > static_cast<quint64>(MaxElfSections)) {
        return failed(QStringLiteral("节区数量 %1 超出上限 %2")
                          .arg(image.sectionCount)
                          .arg(MaxElfSections));
    }
    if (image.sectionCount == 0) {
        return failed(QStringLiteral("ELF 没有节区头表项"));
    }
    if (image.sectionCount > 0
        && image.sectionCount > (0xFFFFFFFFFFFFFFFFULL / image.sectionEntrySize)) {
        return failed(QStringLiteral("节区头表大小溢出"));
    }
    const quint64 sectionBytes = image.sectionCount * image.sectionEntrySize;
    if (!image.contains(image.sectionOffset, sectionBytes)) {
        return failed(QStringLiteral("节区头表越出文件范围（%1 项 × %2 字节）")
                          .arg(image.sectionCount)
                          .arg(image.sectionEntrySize));
    }

    std::optional<SectionHeader> symbolsSection;
    QString tableName;
    for (quint64 index = 0; index < image.sectionCount; ++index) {
        const std::optional<SectionHeader> section = image.section(index);
        if (!section.has_value()) {
            continue;
        }
        if (section->type == kShtSymtab) {
            symbolsSection = section;
            tableName = QStringLiteral(".symtab");
            break;
        }
    }
    if (!symbolsSection.has_value()) {
        for (quint64 index = 0; index < image.sectionCount; ++index) {
            const std::optional<SectionHeader> section = image.section(index);
            if (!section.has_value()) {
                continue;
            }
            if (section->type == kShtDynsym) {
                symbolsSection = section;
                tableName = QStringLiteral(".dynsym");
                break;
            }
        }
    }
    if (!symbolsSection.has_value()) {
        return failed(QStringLiteral("ELF 里没有 .symtab 或 .dynsym 符号表"));
    }
    if (symbolsSection->type == kShtNobits) {
        return failed(QStringLiteral("符号表是 NOBITS 节，无法读取"));
    }
    if (!image.contains(symbolsSection->offset, symbolsSection->size)) {
        return failed(QStringLiteral("%1 节越出文件范围").arg(tableName));
    }

    const quint64 expectedSymbolSize = image.is64 ? 24 : 16;
    const quint64 entrySize =
        symbolsSection->entsize == 0 ? expectedSymbolSize : symbolsSection->entsize;
    if (entrySize < expectedSymbolSize) {
        return failed(QStringLiteral("符号表条目大小异常：%1，至少需要 %2")
                          .arg(entrySize)
                          .arg(expectedSymbolSize));
    }
    if (symbolsSection->size % entrySize != 0) {
        return failed(QStringLiteral("符号表大小 %1 不是条目大小 %2 的整数倍")
                          .arg(symbolsSection->size)
                          .arg(entrySize));
    }
    const quint64 entryCount = symbolsSection->size / entrySize;

    if (symbolsSection->link == 0) {
        return failed(QStringLiteral("%1 没有链接字符串表（sh_link=0）").arg(tableName));
    }
    if (symbolsSection->link >= image.sectionCount) {
        return failed(QStringLiteral("%1 引用的字符串表索引 %2 超出节区数量")
                          .arg(tableName)
                          .arg(symbolsSection->link));
    }
    const std::optional<SectionHeader> strtab = image.section(symbolsSection->link);
    if (!strtab.has_value()) {
        return failed(QStringLiteral("读不到 %1 的字符串表").arg(tableName));
    }
    if (strtab->type == kShtNobits || !image.contains(strtab->offset, strtab->size)) {
        return failed(QStringLiteral("%1 的字符串表越出文件范围").arg(tableName));
    }
    // The linked section is trusted as the string table even when its type is
    // not SHT_STRTAB: the symbols are still usable, names may just be empty.

    ElfSymbolTable table;
    table.valid = true;
    table.is64Bit = image.is64;
    table.tableName = tableName;
    if (entryCount > static_cast<quint64>(MaxElfSymbols)) {
        table.truncated = true;
    }
    const quint64 parseCount = std::min<quint64>(entryCount, MaxElfSymbols);
    table.symbols.reserve(static_cast<qsizetype>(parseCount > 0 ? parseCount - 1 : 0));

    // Entry 0 is the reserved null symbol.
    for (quint64 index = 1; index < parseCount; ++index) {
        const quint64 entry = symbolsSection->offset + index * entrySize;
        const quint64 nameOffset = readLittle(data, entry, 4);
        quint8 info = 0;
        quint16 sectionIndex = 0;
        quint64 value = 0;
        quint64 size = 0;
        if (image.is64) {
            info = static_cast<quint8>(data.at(static_cast<qsizetype>(entry) + 4));
            sectionIndex = static_cast<quint16>(
                readLittle(data, entry + 6, 2));
            value = readLittle(data, entry + 8, 8);
            size = readLittle(data, entry + 16, 8);
        } else {
            value = readLittle(data, entry + 4, 4);
            size = readLittle(data, entry + 8, 4);
            info = static_cast<quint8>(data.at(static_cast<qsizetype>(entry) + 12));
            sectionIndex = static_cast<quint16>(
                readLittle(data, entry + 14, 2));
        }

        ElfSymbol symbol;
        symbol.name = readSymbolName(data, *strtab, nameOffset, &table.truncated);
        // Section symbols usually carry no name; they are not useful in a
        // symbol picker and would only consume the bounded row budget.
        if (symbol.name.isEmpty()) {
            continue;
        }
        symbol.value = value;
        symbol.size = size;
        symbol.type = static_cast<quint8>(info & 0x0F);
        symbol.bind = static_cast<quint8>((info >> 4) & 0x0F);
        symbol.sectionIndex = sectionIndex;
        table.symbols.append(std::move(symbol));
    }
    return table;
}

QString formatCodeAddress(quint64 address)
{
    const int width = address > 0xFFFFFFFFULL ? 16 : 8;
    return QStringLiteral("0x%1")
        .arg(QString::number(address, 16).rightJustified(width, QLatin1Char('0')));
}

QString elfSymbolTypeName(quint8 type)
{
    switch (type) {
    case static_cast<quint8>(ElfSymbolType::Notype):
        return QStringLiteral("NOTYPE");
    case static_cast<quint8>(ElfSymbolType::Object):
        return QStringLiteral("OBJECT");
    case static_cast<quint8>(ElfSymbolType::Func):
        return QStringLiteral("FUNC");
    case static_cast<quint8>(ElfSymbolType::Section):
        return QStringLiteral("SECTION");
    case static_cast<quint8>(ElfSymbolType::File):
        return QStringLiteral("FILE");
    case static_cast<quint8>(ElfSymbolType::Common):
        return QStringLiteral("COMMON");
    case static_cast<quint8>(ElfSymbolType::Tls):
        return QStringLiteral("TLS");
    case static_cast<quint8>(ElfSymbolType::GnuIfunc):
        return QStringLiteral("GNU_IFUNC");
    default:
        break;
    }
    return QStringLiteral("TYPE_%1").arg(type);
}

QString elfSymbolBindName(quint8 bind)
{
    switch (bind) {
    case static_cast<quint8>(ElfSymbolBind::Local):
        return QStringLiteral("LOCAL");
    case static_cast<quint8>(ElfSymbolBind::Global):
        return QStringLiteral("GLOBAL");
    case static_cast<quint8>(ElfSymbolBind::Weak):
        return QStringLiteral("WEAK");
    case static_cast<quint8>(ElfSymbolBind::GnuUnique):
        return QStringLiteral("GNU_UNIQUE");
    default:
        break;
    }
    return QStringLiteral("BIND_%1").arg(bind);
}

} // namespace egt::debug
