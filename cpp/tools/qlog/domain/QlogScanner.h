#pragma once

#include "tools/qlog/domain/QlogProtocol.h"

#include <QVector>

namespace egt::qlog {

/// Width of one fixed-size argument in the ARGS block, in bytes.
/// Returns -1 for FieldType::Str, whose encoding is 1 length byte + content.
int fixedFieldWidth(FieldType type, const ProtocolConfig &config);

/// TypeScanner: printf format text -> argument types (wire format §4.4).
///
/// The state machine matches the firmware's compile-time classification:
/// `%%` consumes nothing, flags/width/precision are ignored, `hh h ll l j z t`
/// select the width class, floats are always 64-bit, `%s` is a length-prefixed
/// byte string, `%c` occupies a 4-byte integer slot, `%p` uses `ptrBytes` and
/// unknown conversions consume a 4-byte integer. A trailing lone `%` consumes
/// nothing.
QVector<FieldType> scanTypes(const QString &format, int longBytes = 4);

} // namespace egt::qlog
