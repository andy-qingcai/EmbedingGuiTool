#pragma once

#include <QByteArray>
#include <QString>

namespace egt::autotest {

/// Parse hex text the way people type it: whitespace and `` , ; : -`` separators
/// are ignored, each byte may carry a ``0x`` prefix. An empty string is empty.
/// Returns false (and a Chinese error) for a bad character or odd digit count.
bool parseHex(const QString &text, QByteArray *out, QString *error);

/// Bytes as separated uppercase hex pairs (``01 A0 FF``).
QString formatHex(const QByteArray &data);

/// Decode bytes for display; undecodable input becomes U+FFFD, never throws.
QString safeDecode(const QByteArray &data, const QString &encoding);

} // namespace egt::autotest
