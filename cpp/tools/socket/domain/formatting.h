#pragma once

#include "tools/socket/domain/message.h"

#include <QByteArray>
#include <QString>

namespace egt::socket {

/// How the receive area renders a payload.
enum class DisplayFormat {
    Text,
    Hex,
    Mixed,
};

QString displayFormatLabel(DisplayFormat format);

/// "HH:MM:SS.mmm" in local time.
QString formatTimestamp(qint64 timestampNs);

/// One log line: optional timestamp, direction tag, payload in the chosen format.
QString formatMessage(const NetMessage &message, DisplayFormat format = DisplayFormat::Text,
                      bool showTimestamp = true);

/// Bytes as separated uppercase hex pairs ("01 A0 FF").
QString formatHex(const QByteArray &data, QChar separator = QLatin1Char(' '));

/// Parse hex text into bytes.
///
/// Tolerant of how people actually type hex: whitespace and `, ; : -`
/// separators are ignored, and each byte may carry a `0x` prefix. An empty or
/// separator-only string yields an empty array. Anything else - a non-hex
/// character or an odd number of digits - throws HexFormatError.
QByteArray parseHex(const QString &text);

} // namespace egt::socket
