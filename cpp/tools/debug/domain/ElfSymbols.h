#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include <optional>

namespace egt::debug {

/// A pathological symtab must not exhaust memory; the reader stops after this
/// many entries and marks the result truncated.
inline constexpr int MaxElfSymbols = 65536;
/// Section headers are walked before the symbol table; cap that walk too.
inline constexpr int MaxElfSections = 65536;
/// Symbol names live in a string table; a missing NUL must not scan forever.
inline constexpr int MaxElfSymbolNameBytes = 4096;

/// ELF STT_* values this tool cares about. The raw value is kept in
/// ``ElfSymbol::type`` so an unknown type still round-trips.
enum class ElfSymbolType : quint8 {
    Notype = 0,
    Object = 1,
    Func = 2,
    Section = 3,
    File = 4,
    Common = 5,
    Tls = 6,
    GnuIfunc = 10,
};

/// ELF STB_* values (the high nibble of st_info).
enum class ElfSymbolBind : quint8 {
    Local = 0,
    Global = 1,
    Weak = 2,
    GnuUnique = 10,
};

/// Clear the ARM/Thumb interworking bit (bit 0) from a code address.
inline quint64 normalizeCodeAddress(quint64 address)
{
    return address & ~quint64(1);
}

/// One symbol table entry. ``value`` is the raw ELF st_value, including the
/// ARM/Thumb bit for code symbols; use ``address()`` for a memory address.
struct ElfSymbol {
    QString name;
    quint64 value = 0;
    quint64 size = 0;
    quint8 type = 0;
    quint8 bind = 0;
    quint16 sectionIndex = 0;

    /// True when the raw value carries the Thumb interworking bit.
    bool thumbBit() const { return (value & 1ULL) != 0; }
    /// The code address with the Thumb bit cleared.
    quint64 address() const { return normalizeCodeAddress(value); }
    /// STT_FUNC or STT_NOTYPE; the two types functionAt considers.
    bool functionLike() const;
    /// A symbol with a real definition in a section.
    bool defined() const;
};

/// The parsed symbol table of one ELF file.
///
/// ``valid`` is true only when a symbol table and its linked string table were
/// found and read. On failure ``error`` is a user-visible Chinese sentence and
/// ``symbols`` is empty; nothing is guessed.
struct ElfSymbolTable {
    bool valid = false;
    bool is64Bit = false;
    /// True when MaxElfSymbols or MaxElfSymbolNameBytes truncated the result.
    bool truncated = false;
    /// ``.symtab`` or ``.dynsym``.
    QString tableName;
    QVector<ElfSymbol> symbols;
    QString error;

    /// Exact name match; a defined symbol wins over an undefined one.
    /// An empty name never matches.
    const ElfSymbol *findSymbolByName(const QString &name) const;

    /// The function-like symbol that covers ``address``.
    ///
    /// The Thumb bit is cleared before comparing. A sized symbol covers
    /// ``[value, value + size)``; an unsized one covers everything up to the
    /// next function-like symbol. An address in a gap (or before the first
    /// symbol) returns nullptr rather than a misleading neighbour.
    const ElfSymbol *functionAt(quint64 address) const;

    /// Number of named entries (the null and unnamed section symbols are not
    /// included).
    int size() const { return static_cast<int>(symbols.size()); }
};

/// Parse the symbol table of an ELF32 or ELF64 little-endian image.
///
/// Supported: the section header table, ``.symtab`` with its linked string
/// table and ``.dynsym`` as a fallback. Only symbol metadata is read; there is
/// no DWARF line table, no disassembly and no relocation handling. Never
/// throws: malformed images return a table with ``valid == false``.
ElfSymbolTable parseElfSymbols(const QByteArray &data);

/// ``0x00001234`` style text (at least 8 hex digits, 16 above 4 GiB).
QString formatCodeAddress(quint64 address);

/// Human-readable names for the raw STT_*/STB_* nibbles.
QString elfSymbolTypeName(quint8 type);
QString elfSymbolBindName(quint8 bind);

} // namespace egt::debug
