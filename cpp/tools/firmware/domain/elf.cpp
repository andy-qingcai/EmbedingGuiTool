#include "tools/firmware/domain/elf.h"

#include "tools/firmware/domain/errors.h"

#include <QHash>
#include <QStringList>

#include <algorithm>
#include <optional>

namespace egt::firmware {
namespace {

constexpr quint8 kClass32 = 1;
constexpr quint8 kClass64 = 2;
constexpr quint8 kDataLsb = 1;
constexpr quint8 kDataMsb = 2;

constexpr quint32 kShtSymtab = 2;
constexpr quint32 kShtStrtab = 3;
constexpr quint32 kShtNote = 7;
constexpr quint32 kShtNobits = 8;
constexpr quint32 kShtDynsym = 11;

constexpr quint64 kShfWrite = 0x1;
constexpr quint64 kShfAlloc = 0x2;
constexpr quint64 kShfExec = 0x4;

constexpr quint32 kShnUndef = 0;
constexpr quint32 kShnAbs = 0xFFF1;
constexpr quint32 kShnCommon = 0xFFF2;
constexpr quint32 kShnXindex = 0xFFFF;

constexpr quint8 kSttObject = 1;
constexpr quint8 kSttFunc = 2;

const QHash<quint32, QString> &sectionTypes()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("NULL")},
        {1, QStringLiteral("PROGBITS")},
        {2, QStringLiteral("SYMTAB")},
        {3, QStringLiteral("STRTAB")},
        {4, QStringLiteral("RELA")},
        {5, QStringLiteral("HASH")},
        {6, QStringLiteral("DYNAMIC")},
        {7, QStringLiteral("NOTE")},
        {8, QStringLiteral("NOBITS")},
        {9, QStringLiteral("REL")},
        {10, QStringLiteral("SHLIB")},
        {11, QStringLiteral("DYNSYM")},
        {14, QStringLiteral("INIT_ARRAY")},
        {15, QStringLiteral("FINI_ARRAY")},
        {16, QStringLiteral("PREINIT_ARRAY")},
        {17, QStringLiteral("GROUP")},
        {18, QStringLiteral("SYMTAB_SHNDX")},
        {19, QStringLiteral("RELR")},
        {0x70000001, QStringLiteral("ARM_EXIDX")},
        {0x70000003, QStringLiteral("ARM_ATTRIBUTES")},
        {0x6FFFFFF5, QStringLiteral("GNU_ATTRIBUTES")},
        {0x6FFFFFF6, QStringLiteral("GNU_HASH")},
        {0x6FFFFFFD, QStringLiteral("GNU_VERDEF")},
        {0x6FFFFFFE, QStringLiteral("GNU_VERNEED")},
        {0x6FFFFFFF, QStringLiteral("GNU_VERSYM")},
    };
    return table;
}

const QHash<quint32, QString> &segmentTypes()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("NULL")},
        {1, QStringLiteral("LOAD")},
        {2, QStringLiteral("DYNAMIC")},
        {3, QStringLiteral("INTERP")},
        {4, QStringLiteral("NOTE")},
        {5, QStringLiteral("SHLIB")},
        {6, QStringLiteral("PHDR")},
        {7, QStringLiteral("TLS")},
        {0x6474E550, QStringLiteral("GNU_EH_FRAME")},
        {0x6474E551, QStringLiteral("GNU_STACK")},
        {0x6474E552, QStringLiteral("GNU_RELRO")},
        {0x6474E553, QStringLiteral("GNU_PROPERTY")},
        {0x70000001, QStringLiteral("ARM_EXIDX")},
    };
    return table;
}

const QHash<quint32, QString> &machines()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("None")},
        {2, QStringLiteral("SPARC")},
        {3, QStringLiteral("x86")},
        {4, QStringLiteral("Motorola 68000")},
        {8, QStringLiteral("MIPS")},
        {20, QStringLiteral("PowerPC")},
        {21, QStringLiteral("PowerPC64")},
        {22, QStringLiteral("IBM S/390")},
        {40, QStringLiteral("ARM")},
        {42, QStringLiteral("SuperH")},
        {43, QStringLiteral("SPARC v9")},
        {45, QStringLiteral("ARC")},
        {50, QStringLiteral("IA-64")},
        {62, QStringLiteral("x86-64")},
        {83, QStringLiteral("AVR")},
        {92, QStringLiteral("OpenRISC")},
        {94, QStringLiteral("Xtensa")},
        {105, QStringLiteral("MSP430")},
        {113, QStringLiteral("Altera Nios II")},
        {140, QStringLiteral("Texas Instruments msp430")},
        {164, QStringLiteral("QUALCOMM Hexagon")},
        {173, QStringLiteral("Renesas RX")},
        {183, QStringLiteral("AArch64")},
        {188, QStringLiteral("Tilera TILEPro")},
        {189, QStringLiteral("Xilinx MicroBlaze")},
        {195, QStringLiteral("ARCv2")},
        {243, QStringLiteral("RISC-V")},
        {247, QStringLiteral("Linux BPF")},
        {252, QStringLiteral("C-SKY")},
        {258, QStringLiteral("LoongArch")},
    };
    return table;
}

const QHash<quint32, QString> &machineDetails()
{
    // e_machine has no Cortex-M value: the core reads as plain ARM.
    static const QHash<quint32, QString> table{
        {40, QStringLiteral("Cortex-M / Cortex-A / Cortex-R")},
    };
    return table;
}

const QHash<quint32, QString> &osabis()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("SYSV")},
        {1, QStringLiteral("HP-UX")},
        {2, QStringLiteral("NetBSD")},
        {3, QStringLiteral("Linux")},
        {6, QStringLiteral("Solaris")},
        {7, QStringLiteral("AIX")},
        {8, QStringLiteral("IRIX")},
        {9, QStringLiteral("FreeBSD")},
        {12, QStringLiteral("OpenBSD")},
        {97, QStringLiteral("ARM EABI")},
        {255, QStringLiteral("Standalone")},
    };
    return table;
}

const QHash<quint32, QString> &fileTypes()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("NONE")},
        {1, QStringLiteral("REL")},
        {2, QStringLiteral("EXEC")},
        {3, QStringLiteral("DYN")},
        {4, QStringLiteral("CORE")},
    };
    return table;
}

const QHash<quint32, QString> &symbolTypes()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("NOTYPE")},
        {1, QStringLiteral("OBJECT")},
        {2, QStringLiteral("FUNC")},
        {3, QStringLiteral("SECTION")},
        {4, QStringLiteral("FILE")},
        {5, QStringLiteral("COMMON")},
        {6, QStringLiteral("TLS")},
        {10, QStringLiteral("GNU_IFUNC")},
    };
    return table;
}

const QHash<quint32, QString> &symbolBinds()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("LOCAL")},
        {1, QStringLiteral("GLOBAL")},
        {2, QStringLiteral("WEAK")},
        {10, QStringLiteral("GNU_UNIQUE")},
    };
    return table;
}

const QHash<quint32, QString> &visibilities()
{
    static const QHash<quint32, QString> table{
        {0, QStringLiteral("DEFAULT")},
        {1, QStringLiteral("INTERNAL")},
        {2, QStringLiteral("HIDDEN")},
        {3, QStringLiteral("PROTECTED")},
    };
    return table;
}

QString typeName(const QHash<quint32, QString> &table, quint32 value)
{
    const auto it = table.constFind(value);
    return it == table.constEnd() ? QStringLiteral("0x%1").arg(QString::number(value, 16).toUpper())
                                  : it.value();
}

/// Bounds-checked, endian-aware random access into the file bytes.
class Reader {
public:
    Reader(const QByteArray &data, bool little)
        : m_data(data)
        , m_little(little)
    {
    }

    quint64 size() const { return static_cast<quint64>(m_data.size()); }

    void require(quint64 offset, quint64 length, const QString &what) const
    {
        if (offset > size() || length > size() - offset) {
            throw ElfError(QStringLiteral("%1超出文件末尾：需要偏移 0x%2 起的 %3 字节，"
                                          "文件只有 %4 字节（文件被截断）")
                               .arg(what,
                                    QString::number(offset, 16).toUpper(),
                                    QString::number(length),
                                    QString::number(size())));
        }
    }

    quint8 u8(quint64 offset, const QString &what) const
    {
        require(offset, 1, what);
        return static_cast<quint8>(m_data.at(static_cast<int>(offset)));
    }

    quint16 u16(quint64 offset, const QString &what) const
    {
        require(offset, 2, what);
        const auto *p = reinterpret_cast<const uchar *>(m_data.constData() + offset);
        if (m_little) {
            return static_cast<quint16>(p[0] | (p[1] << 8));
        }
        return static_cast<quint16>((p[0] << 8) | p[1]);
    }

    quint32 u32(quint64 offset, const QString &what) const
    {
        require(offset, 4, what);
        const auto *p = reinterpret_cast<const uchar *>(m_data.constData() + offset);
        if (m_little) {
            return static_cast<quint32>(p[0]) | (static_cast<quint32>(p[1]) << 8)
                | (static_cast<quint32>(p[2]) << 16) | (static_cast<quint32>(p[3]) << 24);
        }
        return (static_cast<quint32>(p[0]) << 24) | (static_cast<quint32>(p[1]) << 16)
            | (static_cast<quint32>(p[2]) << 8) | static_cast<quint32>(p[3]);
    }

    quint64 u64(quint64 offset, const QString &what) const
    {
        require(offset, 8, what);
        const auto *p = reinterpret_cast<const uchar *>(m_data.constData() + offset);
        quint64 value = 0;
        if (m_little) {
            for (int i = 7; i >= 0; --i) {
                value = (value << 8) | p[i];
            }
        } else {
            for (int i = 0; i < 8; ++i) {
                value = (value << 8) | p[i];
            }
        }
        return value;
    }

    QByteArray slice(quint64 offset, quint64 length) const
    {
        return m_data.mid(static_cast<int>(offset), static_cast<int>(length));
    }

private:
    const QByteArray &m_data;
    bool m_little;
};

/// One NUL-terminated string; an out-of-range offset reads as empty.
QString cstring(const QByteArray &table, quint32 offset)
{
    if (offset == 0 || static_cast<quint64>(offset) >= static_cast<quint64>(table.size())) {
        return {};
    }
    const int start = static_cast<int>(offset);
    int end = table.indexOf('\0', start);
    if (end < 0) {
        end = table.size();
    }
    return QString::fromUtf8(table.constData() + start, end - start);
}

QStringList flagList(quint64 flags, std::initializer_list<std::pair<quint64, const char *>> bits)
{
    QStringList names;
    for (const auto &[bit, text] : bits) {
        if ((flags & bit) != 0) {
            names.append(QString::fromLatin1(text));
        }
    }
    return names;
}

struct SectionFields {
    quint32 name = 0;
    quint32 type = 0;
    quint64 flags = 0;
    quint64 addr = 0;
    quint64 offset = 0;
    quint64 size = 0;
    quint32 link = 0;
    quint32 info = 0;
    quint64 addralign = 0;
    quint64 entsize = 0;
};

SectionFields readSectionFields(const Reader &reader, quint64 base, bool is64)
{
    SectionFields fields;
    if (is64) {
        fields.name = reader.u32(base + 0, QStringLiteral("节头表项"));
        fields.type = reader.u32(base + 4, QStringLiteral("节头表项"));
        fields.flags = reader.u64(base + 8, QStringLiteral("节头表项"));
        fields.addr = reader.u64(base + 16, QStringLiteral("节头表项"));
        fields.offset = reader.u64(base + 24, QStringLiteral("节头表项"));
        fields.size = reader.u64(base + 32, QStringLiteral("节头表项"));
        fields.link = reader.u32(base + 40, QStringLiteral("节头表项"));
        fields.info = reader.u32(base + 44, QStringLiteral("节头表项"));
        fields.addralign = reader.u64(base + 48, QStringLiteral("节头表项"));
        fields.entsize = reader.u64(base + 56, QStringLiteral("节头表项"));
    } else {
        fields.name = reader.u32(base + 0, QStringLiteral("节头表项"));
        fields.type = reader.u32(base + 4, QStringLiteral("节头表项"));
        fields.flags = reader.u32(base + 8, QStringLiteral("节头表项"));
        fields.addr = reader.u32(base + 12, QStringLiteral("节头表项"));
        fields.offset = reader.u32(base + 16, QStringLiteral("节头表项"));
        fields.size = reader.u32(base + 20, QStringLiteral("节头表项"));
        fields.link = reader.u32(base + 24, QStringLiteral("节头表项"));
        fields.info = reader.u32(base + 28, QStringLiteral("节头表项"));
        fields.addralign = reader.u32(base + 32, QStringLiteral("节头表项"));
        fields.entsize = reader.u32(base + 36, QStringLiteral("节头表项"));
    }
    return fields;
}

struct SectionsResult {
    QList<ElfSection> sections;
    std::optional<QList<quint64>> sectionZero;
};

QList<quint64> readSectionZeroFields(const SectionFields &fields)
{
    return {fields.name,
            fields.type,
            fields.flags,
            fields.addr,
            fields.offset,
            fields.size,
            fields.link,
            fields.info,
            fields.addralign,
            fields.entsize};
}

SectionsResult readSections(const Reader &reader,
                            bool is64,
                            quint64 shoff,
                            quint64 shentsize,
                            quint64 shnum,
                            quint64 shstrndx)
{
    SectionsResult result;
    if (shoff == 0) {
        return result;
    }
    const quint64 expected = is64 ? 64 : 40;
    if (shentsize < expected) {
        throw ElfError(QStringLiteral("节头表项大小非法：%1 < %2")
                           .arg(shentsize)
                           .arg(expected));
    }
    reader.require(shoff, expected, QStringLiteral("节头表第 0 项（扩展编号）"));
    const SectionFields sectionZero = readSectionFields(reader, shoff, is64);
    result.sectionZero = readSectionZeroFields(sectionZero);

    quint64 count = shnum;
    if (count == 0) {
        count = sectionZero.size; // sh_size of the null section
    }
    quint64 namesIndex = shstrndx;
    if (namesIndex == kShnXindex) {
        namesIndex = sectionZero.link; // sh_link of the null section
    }
    if (count == 0) {
        return result;
    }
    if (count > 100000) {
        throw ElfError(QStringLiteral("节头表项数异常：%1").arg(count));
    }
    reader.require(shoff, count * shentsize, QStringLiteral("%1 项节头表").arg(count));

    QList<SectionFields> raw;
    raw.reserve(static_cast<qsizetype>(count));
    for (quint64 index = 0; index < count; ++index) {
        raw.append(readSectionFields(reader, shoff + index * shentsize, is64));
    }

    QByteArray names;
    if (namesIndex > 0 && namesIndex < count) {
        const SectionFields &nameSection = raw.at(static_cast<qsizetype>(namesIndex));
        if (nameSection.size > 0) {
            reader.require(nameSection.offset, nameSection.size, QStringLiteral("节名串表"));
            names = reader.slice(nameSection.offset, nameSection.size);
        }
    }

    result.sections.reserve(raw.size());
    for (qsizetype index = 0; index < raw.size(); ++index) {
        const SectionFields &fields = raw.at(index);
        ElfSection section;
        section.index = static_cast<int>(index);
        section.name = index == 0 ? QString() : cstring(names, fields.name);
        section.type = fields.type;
        section.typeName = typeName(sectionTypes(), fields.type);
        section.flags = fields.flags;
        section.flagsNames = flagList(fields.flags,
                                      {{kShfAlloc, "ALLOC"}, {kShfExec, "EXEC"}, {kShfWrite, "WRITE"}});
        section.addr = fields.addr;
        section.offset = fields.offset;
        section.size = fields.size;
        section.entsize = fields.entsize;
        section.link = fields.link;
        section.info = fields.info;
        result.sections.append(section);
    }
    return result;
}

QByteArray sectionBytes(const Reader &reader, const ElfSection &section)
{
    if (section.type == kShtNobits || section.size == 0) {
        return {};
    }
    const QString name = section.name.isEmpty() ? QString::number(section.index) : section.name;
    reader.require(section.offset, section.size, QStringLiteral("节 %1 的内容").arg(name));
    return reader.slice(section.offset, section.size);
}

QList<ElfSegment> readSegments(const Reader &reader,
                               bool is64,
                               quint64 phoff,
                               quint64 phentsize,
                               quint64 phnum)
{
    QList<ElfSegment> segments;
    if (phoff == 0 || phnum == 0) {
        return segments;
    }
    const quint64 expected = is64 ? 56 : 32;
    if (phentsize < expected) {
        throw ElfError(QStringLiteral("程序头表项大小非法：%1 < %2")
                           .arg(phentsize)
                           .arg(expected));
    }
    if (phnum > 10000) {
        throw ElfError(QStringLiteral("程序头表项数异常：%1").arg(phnum));
    }
    reader.require(phoff, phnum * phentsize, QStringLiteral("%1 项程序头表").arg(phnum));

    segments.reserve(static_cast<qsizetype>(phnum));
    for (quint64 index = 0; index < phnum; ++index) {
        const quint64 base = phoff + index * phentsize;
        ElfSegment segment;
        segment.index = static_cast<int>(index);
        if (is64) {
            segment.type = reader.u32(base + 0, QStringLiteral("程序头表项"));
            segment.flags = reader.u32(base + 4, QStringLiteral("程序头表项"));
            segment.offset = reader.u64(base + 8, QStringLiteral("程序头表项"));
            segment.vaddr = reader.u64(base + 16, QStringLiteral("程序头表项"));
            segment.paddr = reader.u64(base + 24, QStringLiteral("程序头表项"));
            segment.filesz = reader.u64(base + 32, QStringLiteral("程序头表项"));
            segment.memsz = reader.u64(base + 40, QStringLiteral("程序头表项"));
            segment.align = reader.u64(base + 48, QStringLiteral("程序头表项"));
        } else {
            segment.type = reader.u32(base + 0, QStringLiteral("程序头表项"));
            segment.offset = reader.u32(base + 4, QStringLiteral("程序头表项"));
            segment.vaddr = reader.u32(base + 8, QStringLiteral("程序头表项"));
            segment.paddr = reader.u32(base + 12, QStringLiteral("程序头表项"));
            segment.filesz = reader.u32(base + 16, QStringLiteral("程序头表项"));
            segment.memsz = reader.u32(base + 20, QStringLiteral("程序头表项"));
            segment.flags = reader.u32(base + 24, QStringLiteral("程序头表项"));
            segment.align = reader.u32(base + 28, QStringLiteral("程序头表项"));
        }
        segment.typeName = typeName(segmentTypes(), segment.type);
        segment.flagsNames = flagList(segment.flags,
                                      {{0x4, "READ"}, {0x2, "WRITE"}, {0x1, "EXEC"}});
        segments.append(segment);
    }
    return segments;
}

QString symbolSectionName(const QList<ElfSection> &sections, quint32 index)
{
    if (index == kShnUndef) {
        return QStringLiteral("UNDEF");
    }
    if (index == kShnAbs) {
        return QStringLiteral("ABS");
    }
    if (index == kShnCommon) {
        return QStringLiteral("COMMON");
    }
    if (index > 0 && index < static_cast<quint32>(sections.size())) {
        const QString &name = sections.at(static_cast<qsizetype>(index)).name;
        return name.isEmpty() ? QStringLiteral("<%1>").arg(index) : name;
    }
    return QStringLiteral("RESERVED");
}

QList<ElfSymbol> readSymbols(const Reader &reader,
                             const QList<ElfSection> &sections,
                             bool is64)
{
    const quint64 expected = is64 ? 24 : 16;
    QList<ElfSymbol> symbols;
    QHash<quint32, QByteArray> stringTables;

    for (const ElfSection &section : sections) {
        if (section.type != kShtSymtab && section.type != kShtDynsym) {
            continue;
        }
        if (section.size == 0) {
            continue;
        }
        const QString sectionName = section.name.isEmpty() ? QString::number(section.index)
                                                           : section.name;
        const quint64 entsize = section.entsize == 0 ? expected : section.entsize;
        if (entsize < expected) {
            throw ElfError(QStringLiteral("符号表 %1 的表项大小非法：%2 < %3")
                               .arg(sectionName)
                               .arg(entsize)
                               .arg(expected));
        }
        reader.require(section.offset, section.size, QStringLiteral("符号表 %1").arg(sectionName));
        if (section.size % entsize != 0) {
            throw ElfError(QStringLiteral("符号表 %1 的大小 %2 不是表项大小 %3 的整数倍")
                               .arg(sectionName)
                               .arg(section.size)
                               .arg(entsize));
        }

        if (!stringTables.contains(section.link)) {
            QByteArray table;
            if (section.link < static_cast<quint32>(sections.size())) {
                const ElfSection &stringSection = sections.at(static_cast<qsizetype>(section.link));
                if (stringSection.type == kShtStrtab) {
                    table = sectionBytes(reader, stringSection);
                }
            }
            stringTables.insert(section.link, table);
        }
        const QByteArray strings = stringTables.value(section.link);
        const QString tableName = section.type == kShtDynsym ? QStringLiteral("dynsym")
                                                             : QStringLiteral("symtab");

        const quint64 count = section.size / entsize;
        for (quint64 index = 0; index < count; ++index) {
            const quint64 base = section.offset + index * entsize;
            quint32 stName = 0;
            quint64 stValue = 0;
            quint64 stSize = 0;
            quint8 stInfo = 0;
            quint8 stOther = 0;
            quint16 stShndx = 0;
            if (is64) {
                stName = reader.u32(base + 0, QStringLiteral("符号表项"));
                stInfo = reader.u8(base + 4, QStringLiteral("符号表项"));
                stOther = reader.u8(base + 5, QStringLiteral("符号表项"));
                stShndx = reader.u16(base + 6, QStringLiteral("符号表项"));
                stValue = reader.u64(base + 8, QStringLiteral("符号表项"));
                stSize = reader.u64(base + 16, QStringLiteral("符号表项"));
            } else {
                stName = reader.u32(base + 0, QStringLiteral("符号表项"));
                stValue = reader.u32(base + 4, QStringLiteral("符号表项"));
                stSize = reader.u32(base + 8, QStringLiteral("符号表项"));
                stInfo = reader.u8(base + 12, QStringLiteral("符号表项"));
                stOther = reader.u8(base + 13, QStringLiteral("符号表项"));
                stShndx = reader.u16(base + 14, QStringLiteral("符号表项"));
            }
            const QString name = cstring(strings, stName);
            if (name.isEmpty()) {
                continue;
            }
            ElfSymbol symbol;
            symbol.name = name;
            symbol.value = stValue;
            symbol.size = stSize;
            symbol.type = stInfo & 0xF;
            symbol.typeName = typeName(symbolTypes(), symbol.type);
            symbol.bind = (stInfo >> 4) & 0xF;
            symbol.bindName = typeName(symbolBinds(), symbol.bind);
            symbol.visibility = stOther & 0x3;
            symbol.visibilityName = typeName(visibilities(), symbol.visibility);
            symbol.sectionIndex = stShndx;
            symbol.sectionName = symbolSectionName(sections, stShndx);
            symbol.table = tableName;
            symbols.append(symbol);
        }
    }
    return symbols;
}

std::optional<QString> readBuildId(const Reader &reader, const QList<ElfSection> &sections, bool little)
{
    for (const ElfSection &section : sections) {
        if (section.type != kShtNote || section.size == 0) {
            continue;
        }
        QByteArray content;
        try {
            content = sectionBytes(reader, section);
        } catch (const ElfError &) {
            continue;
        }
        qint64 position = 0;
        while (position + 12 <= content.size()) {
            const auto *p = reinterpret_cast<const uchar *>(content.constData() + position);
            auto read32 = [p, little](int at) {
                if (little) {
                    return static_cast<quint32>(p[at]) | (static_cast<quint32>(p[at + 1]) << 8)
                        | (static_cast<quint32>(p[at + 2]) << 16)
                        | (static_cast<quint32>(p[at + 3]) << 24);
                }
                return (static_cast<quint32>(p[at]) << 24)
                    | (static_cast<quint32>(p[at + 1]) << 16)
                    | (static_cast<quint32>(p[at + 2]) << 8) | static_cast<quint32>(p[at + 3]);
            };
            const quint32 namesz = read32(0);
            const quint32 descsz = read32(4);
            const quint32 noteType = read32(8);
            position += 12;
            const quint32 namePad = (4 - namesz % 4) % 4;
            const qint64 nameEnd = position + namesz;
            if (nameEnd > content.size()) {
                break;
            }
            QByteArray name = content.mid(static_cast<int>(position), static_cast<int>(namesz));
            while (name.endsWith('\0')) {
                name.chop(1);
            }
            position = nameEnd + namePad;
            const qint64 descEnd = position + descsz;
            if (descEnd > content.size()) {
                break;
            }
            const QByteArray desc = content.mid(static_cast<int>(position), static_cast<int>(descsz));
            position = descEnd + (4 - descsz % 4) % 4;
            if (name == "GNU" && noteType == 3 && !desc.isEmpty()) {
                return QString::fromLatin1(desc.toHex());
            }
        }
    }
    return std::nullopt;
}

} // namespace

ElfReport parseElf(const QByteArray &data, const QString &path)
{
    const quint64 size = static_cast<quint64>(data.size());
    if (size < 4) {
        throw ElfError(QStringLiteral("文件太短，连 ELF 魔数都不完整（只有 %1 字节）").arg(size));
    }
    if (data.left(4) != QByteArray("\x7f" "ELF", 4)) {
        throw ElfError(QStringLiteral("不是 ELF 文件：文件头魔数不是 \\x7fELF"));
    }
    if (size < 16) {
        throw ElfError(QStringLiteral("ELF 标识区被截断（需要 16 字节，只有 %1 字节）").arg(size));
    }

    const quint8 eiClass = static_cast<quint8>(data.at(4));
    const quint8 eiData = static_cast<quint8>(data.at(5));
    if (eiClass != kClass32 && eiClass != kClass64) {
        throw ElfError(QStringLiteral("不支持的 ELF 位宽（EI_CLASS=%1），只支持 32/64 位")
                           .arg(eiClass));
    }
    if (eiData != kDataLsb && eiData != kDataMsb) {
        throw ElfError(QStringLiteral("不支持的数据编码（EI_DATA=%1），只支持小端/大端")
                           .arg(eiData));
    }

    const bool is64 = eiClass == kClass64;
    const bool little = eiData == kDataLsb;
    const Reader reader(data, little);
    // The packed header fields after the 16-byte ident (36 bytes for ELF32,
    // 48 for ELF64); e_ehsize is the total header size (52/64).
    const quint64 headerFieldsSize = is64 ? 48 : 36;
    reader.require(16, headerFieldsSize, QStringLiteral("ELF 文件头"));

    quint16 eType = 0;
    quint16 eMachine = 0;
    quint64 eEntry = 0;
    quint64 ePhoff = 0;
    quint64 eShoff = 0;
    quint32 eFlags = 0;
    quint16 eEhsize = 0;
    quint64 ePhentsize = 0;
    quint64 ePhnum = 0;
    quint64 eShentsize = 0;
    quint64 eShnum = 0;
    quint64 eShstrndx = 0;
    if (is64) {
        eType = reader.u16(16, QStringLiteral("ELF 文件头"));
        eMachine = reader.u16(18, QStringLiteral("ELF 文件头"));
        eEntry = reader.u64(24, QStringLiteral("ELF 文件头"));
        ePhoff = reader.u64(32, QStringLiteral("ELF 文件头"));
        eShoff = reader.u64(40, QStringLiteral("ELF 文件头"));
        eFlags = reader.u32(48, QStringLiteral("ELF 文件头"));
        eEhsize = reader.u16(52, QStringLiteral("ELF 文件头"));
        ePhentsize = reader.u16(54, QStringLiteral("ELF 文件头"));
        ePhnum = reader.u16(56, QStringLiteral("ELF 文件头"));
        eShentsize = reader.u16(58, QStringLiteral("ELF 文件头"));
        eShnum = reader.u16(60, QStringLiteral("ELF 文件头"));
        eShstrndx = reader.u16(62, QStringLiteral("ELF 文件头"));
    } else {
        eType = reader.u16(16, QStringLiteral("ELF 文件头"));
        eMachine = reader.u16(18, QStringLiteral("ELF 文件头"));
        eEntry = reader.u32(24, QStringLiteral("ELF 文件头"));
        ePhoff = reader.u32(28, QStringLiteral("ELF 文件头"));
        eShoff = reader.u32(32, QStringLiteral("ELF 文件头"));
        eFlags = reader.u32(36, QStringLiteral("ELF 文件头"));
        eEhsize = reader.u16(40, QStringLiteral("ELF 文件头"));
        ePhentsize = reader.u16(42, QStringLiteral("ELF 文件头"));
        ePhnum = reader.u16(44, QStringLiteral("ELF 文件头"));
        eShentsize = reader.u16(46, QStringLiteral("ELF 文件头"));
        eShnum = reader.u16(48, QStringLiteral("ELF 文件头"));
        eShstrndx = reader.u16(50, QStringLiteral("ELF 文件头"));
    }
    // A few old files pad the header; accepting that is harmless, a *smaller*
    // header would mean our offsets are guesses.
    if (eEhsize < headerFieldsSize) {
        throw ElfError(QStringLiteral("ELF 文件头长度字段非法：%1 < %2")
                           .arg(eEhsize)
                           .arg(headerFieldsSize));
    }

    const SectionsResult sectionResult =
        readSections(reader, is64, eShoff, eShentsize, eShnum, eShstrndx);
    const QList<ElfSection> &sections = sectionResult.sections;

    quint64 phnum = ePhnum;
    if (phnum == kShnXindex) {
        phnum = sectionResult.sectionZero ? sectionResult.sectionZero->at(7) : 0;
    }
    QList<ElfSegment> segments = readSegments(reader, is64, ePhoff, ePhentsize, phnum);
    QList<ElfSymbol> symbols = readSymbols(reader, sections, is64);
    std::optional<QString> buildId = readBuildId(reader, sections, little);

    quint64 allocBytes = 0;
    for (const ElfSection &section : sections) {
        if ((section.flags & kShfAlloc) != 0) {
            allocBytes += section.size;
        }
    }

    QHash<quint32, quint64> symbolBytes;
    QHash<quint32, int> symbolCounts;
    for (const ElfSymbol &symbol : symbols) {
        if (symbol.sectionIndex > 0 && symbol.sectionIndex < static_cast<quint32>(sections.size())) {
            symbolBytes[symbol.sectionIndex] += symbol.size;
            symbolCounts[symbol.sectionIndex] += 1;
        }
    }

    QList<SectionSize> sectionSizes;
    sectionSizes.reserve(sections.size());
    for (const ElfSection &section : sections) {
        if (section.size == 0) {
            continue;
        }
        SectionSize item;
        item.name = section.name.isEmpty() ? QStringLiteral("<%1>").arg(section.index) : section.name;
        item.size = section.size;
        item.symbolBytes = symbolBytes.value(static_cast<quint32>(section.index));
        item.symbolCount = symbolCounts.value(static_cast<quint32>(section.index));
        sectionSizes.append(item);
    }
    std::stable_sort(sectionSizes.begin(), sectionSizes.end(), [](const SectionSize &a, const SectionSize &b) {
        if (a.size != b.size) {
            return a.size > b.size;
        }
        return a.name < b.name;
    });

    QList<ElfSymbol> sizedSymbols;
    sizedSymbols.reserve(symbols.size());
    for (const ElfSymbol &symbol : symbols) {
        if (symbol.size > 0) {
            sizedSymbols.append(symbol);
        }
    }
    std::stable_sort(sizedSymbols.begin(), sizedSymbols.end(), [](const ElfSymbol &a, const ElfSymbol &b) {
        if (a.size != b.size) {
            return a.size > b.size;
        }
        return a.name < b.name;
    });
    QList<ElfSymbol> topSymbols = sizedSymbols.mid(0, kTopSymbols);

    QList<SectionSize> symbolSections;
    for (const SectionSize &item : sectionSizes) {
        if (item.symbolBytes > 0) {
            symbolSections.append(item);
        }
    }
    std::stable_sort(symbolSections.begin(),
                     symbolSections.end(),
                     [](const SectionSize &a, const SectionSize &b) {
                         if (a.symbolBytes != b.symbolBytes) {
                             return a.symbolBytes > b.symbolBytes;
                         }
                         return a.name < b.name;
                     });
    if (symbolSections.size() > kTopSymbols) {
        symbolSections = symbolSections.mid(0, kTopSymbols);
    }

    ElfReport report;
    report.path = path;
    report.classBits = is64 ? 64 : 32;
    report.endian = little ? QStringLiteral("little") : QStringLiteral("big");
    report.fileType = typeName(fileTypes(), eType);
    report.machine = typeName(machines(), eMachine);
    report.machineDetail = machineDetails().value(eMachine);
    report.entry = eEntry;
    report.flags = eFlags;
    report.osabi = typeName(osabis(), static_cast<quint8>(data.at(7)));
    report.sections = sections;
    report.segments = segments;
    report.symbols = symbols;
    report.buildId = buildId;
    report.allocBytes = allocBytes;
    report.sectionSizes = sectionSizes;
    report.symbolSections = symbolSections;
    report.topSymbols = topSymbols;
    report.functionCount = 0;
    report.objectCount = 0;
    for (const ElfSymbol &symbol : symbols) {
        if (symbol.type == kSttFunc) {
            report.functionCount += 1;
        } else if (symbol.type == kSttObject) {
            report.objectCount += 1;
        }
    }
    return report;
}

} // namespace egt::firmware
