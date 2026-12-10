#pragma once

#include <QByteArray>
#include <QString>

namespace egt::autotest {

/// True when the plan parser can use this encoding name (case-insensitive).
/// Built-in names: utf-8, latin1/iso-8859-1, ascii, utf-16(le/be), utf-32(le/be).
/// On POSIX systems any other name supported by iconv (e.g. gbk) is accepted.
bool isKnownEncoding(const QString &name);

/// Encode text for the wire. Returns false and a Chinese reason when the text
/// cannot be represented in `encoding`.
bool encodeText(const QString &text, const QString &encoding, QByteArray *out, QString *error);

/// Decode bytes for matching/display. Never fails: malformed input becomes
/// U+FFFD, an unknown encoding falls back to UTF-8.
QString decodeText(const QByteArray &bytes, const QString &encoding);

} // namespace egt::autotest
