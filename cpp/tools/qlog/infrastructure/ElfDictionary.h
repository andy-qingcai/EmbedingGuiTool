#pragma once

#include "tools/qlog/domain/QlogDictionary.h"

#include <QByteArray>
#include <QString>

namespace egt::qlog {

struct ElfDictionaryResult {
    bool ok = false;
    Dictionary dictionary;
    /// "ET_REL", "ET_EXEC", "ET_DYN", ... (or empty when unreadable).
    QString elfType;
    /// "symtab" (symbol table), "section" (blind `.qlog_str` scan) or "none".
    QString source;
    int symbolCount = 0;
    int blindCount = 0;
    QString error;
};

/// Build the String ID dictionary from an ELF32/ELF64 little-endian image.
///
/// Preferred path: symbols whose name starts with `qlog_s`, are `STT_OBJECT`
/// with a non-zero size and live in a PROGBITS section; the value read is the
/// C string at the symbol address. When the symbol table yields nothing the
/// `.qlog_str` section is split on NUL (address = section address + offset).
/// ET_REL objects register both the virtual and the section-relative key.
ElfDictionaryResult loadElfDictionary(const QByteArray &data);

} // namespace egt::qlog
