#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace egt::firmware {

/// How many symbols the overview keeps as "largest symbols".
inline constexpr int kTopSymbols = 20;

/// One entry of the ELF section header table.
struct ElfSection {
    int index = 0;
    QString name;
    quint32 type = 0;
    QString typeName;
    quint64 flags = 0;
    QStringList flagsNames;
    quint64 addr = 0;
    quint64 offset = 0;
    quint64 size = 0;
    quint64 entsize = 0;
    quint32 link = 0;
    quint32 info = 0;

    bool isAlloc() const { return (flags & 0x2U) != 0; }
    QString flagsText() const { return flagsNames.join(QLatin1Char('|')); }
};

/// One entry of the ELF program header table (a LOAD segment, a note, ...).
struct ElfSegment {
    int index = 0;
    quint32 type = 0;
    QString typeName;
    quint64 offset = 0;
    quint64 vaddr = 0;
    quint64 paddr = 0;
    quint64 filesz = 0;
    quint64 memsz = 0;
    quint32 flags = 0;
    QStringList flagsNames;
    quint64 align = 0;

    QString flagsText() const { return flagsNames.join(QLatin1Char('|')); }
};

/// One named entry of `.symtab` or `.dynsym`.
struct ElfSymbol {
    QString name;
    quint64 value = 0;
    quint64 size = 0;
    quint8 type = 0;
    QString typeName;
    quint8 bind = 0;
    QString bindName;
    quint8 visibility = 0;
    QString visibilityName;
    quint32 sectionIndex = 0;
    QString sectionName;
    QString table;
};

/// An allocated (or non-empty) section and the symbols that live in it.
struct SectionSize {
    QString name;
    quint64 size = 0;
    quint64 symbolBytes = 0;
    int symbolCount = 0;
};

/// Everything the tool reads out of one ELF file.
struct ElfReport {
    QString path;
    int classBits = 0;
    QString endian;
    QString fileType;
    QString machine;
    QString machineDetail;
    quint64 entry = 0;
    quint64 flags = 0;
    QString osabi;
    QList<ElfSection> sections;
    QList<ElfSegment> segments;
    QList<ElfSymbol> symbols;
    std::optional<QString> buildId;
    quint64 allocBytes = 0;
    QList<SectionSize> sectionSizes;
    /// Sections ranked by the bytes their symbols occupy (largest first).
    QList<SectionSize> symbolSections;
    QList<ElfSymbol> topSymbols;
    int functionCount = 0;
    int objectCount = 0;
};

/// One row of the map's `Memory Configuration` table.
struct MemoryRegion {
    QString name;
    quint64 origin = 0;
    quint64 length = 0;
    QString attributes;
    int line = 0;
};

/// One output section of the linker script / memory map.
struct MapSection {
    QString name;
    quint64 address = 0;
    quint64 size = 0;
    int line = 0;
};

/// A symbol assignment found in the map.
///
/// GNU ld maps usually do not carry symbol sizes, so `size` is empty unless the
/// map printed a size next to the name. `section` is the output section the
/// symbol was listed under, when one was being read.
struct MapSymbol {
    QString name;
    quint64 address = 0;
    std::optional<quint64> size;
    std::optional<QString> section;
    std::optional<QString> expression;
    bool provides = false;
    int line = 0;
};

/// Everything the tool reads out of one GNU ld map file.
struct MapReport {
    QString path;
    QList<MemoryRegion> regions;
    QList<MapSection> sections;
    QList<MapSymbol> symbols;
    QList<MapSymbol> topSymbols;
    quint64 totalSectionSize = 0;
};

} // namespace egt::firmware
