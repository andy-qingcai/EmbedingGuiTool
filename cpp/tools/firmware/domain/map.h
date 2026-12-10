#pragma once

#include "tools/firmware/domain/report.h"

#include <QByteArray>
#include <QString>

namespace egt::firmware {

/// Read one GNU ld map. Throws MapError when it cannot be recognised.
///
/// Understood: the `Memory Configuration` table, the output sections of
/// `Linker script and memory map` (including a load-address suffix) and the
/// symbol assignments printed under a section (`0xADDR name`,
/// `name = expr`, `PROVIDE (name, expr)` and the sized form). Unfamiliar lines
/// are skipped; only a file with none of those structures is refused, naming
/// the first line.
MapReport parseMap(const QByteArray &data, const QString &path = QString());
MapReport parseMap(const QString &text, const QString &path = QString());

} // namespace egt::firmware
