#pragma once

#include "application/DebugPorts.h"

#include <QString>

namespace egt::debug {

/// Reads one ELF file from disk (bounded) and delegates to the pure symbol
/// parser. The file is only opened when the user loads it, never on
/// activation.
class SymbolSource final : public SymbolLoaderPort {
public:
    /// A symbol table only carries metadata, but a wrong path could point at
    /// a multi-gigabyte image; refuse anything larger than this.
    static constexpr qint64 MaxFileBytes = 64 * 1024 * 1024;

    ElfSymbolTable load(const QString &path) override;
};

} // namespace egt::debug
