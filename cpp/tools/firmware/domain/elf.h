#pragma once

#include "tools/firmware/domain/report.h"

#include <QByteArray>
#include <QString>

namespace egt::firmware {

/// Read one ELF image. Throws ElfError for anything unreadable.
///
/// Supported: ELF32/ELF64, little and big endian, the section header table
/// (including the extended-numbering fields), the program header table,
/// `.symtab` / `.dynsym` with their string tables and the GNU build-id note.
/// No DWARF, no disassembly, no relocations.
ElfReport parseElf(const QByteArray &data, const QString &path = QString());

} // namespace egt::firmware
