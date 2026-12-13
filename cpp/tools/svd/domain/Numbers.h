#pragma once

#include <QString>
#include <QStringView>

#include <optional>

namespace egt::svd {

/// Parse an SVD scaledNonNegativeInteger.
///
/// Accepts 0x/0X hex, 0b binary, plain decimal (including leading zeros, which
/// QString's base-0 conversion would reject), and VHDL style 2#0101# /
/// 16#FF#. Returns nullopt for an empty string; on malformed input it fills
/// `error` (when non-null) and returns nullopt as well.
std::optional<quint64> parseSvdInteger(QStringView text, QString *error = nullptr);

/// "0x0000001F" for 32 bits. Uses uppercase digits, lowercase 0x, and clamps
/// the digit count to the 64-bit value representation.
QString formatHexValue(quint64 value, int bits);

} // namespace egt::svd
