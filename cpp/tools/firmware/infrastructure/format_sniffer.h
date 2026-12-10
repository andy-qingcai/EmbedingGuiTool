#pragma once

#include "tools/firmware/application/ports.h"

#include <QByteArray>

namespace egt::firmware {

/// Cheap format sniffing before a parser is chosen.
///
/// ELF is recognised by its magic; map files are text without NUL bytes that
/// mention one of the two GNU ld markers. Anything else is Unknown, which means
/// "let the requested parser decide" rather than "invalid".
FirmwareFormat sniffFormat(const QByteArray &bytes);

} // namespace egt::firmware
