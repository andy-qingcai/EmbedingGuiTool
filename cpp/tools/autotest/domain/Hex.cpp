#include "tools/autotest/domain/Hex.h"

#include "tools/autotest/domain/TextCodec.h"

#include <QStringList>

namespace egt::autotest {

bool parseHex(const QString &text, QByteArray *out, QString *error)
{
    if (out != nullptr) {
        out->clear();
    }
    QString digits;
    digits.reserve(text.size());
    bool afterZero = false;
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        if (ch.isSpace() || ch == QLatin1Char(',') || ch == QLatin1Char(';')
            || ch == QLatin1Char(':') || ch == QLatin1Char('-')) {
            afterZero = false;
            continue;
        }
        if (u == '0') {
            afterZero = true;
            digits.append(ch);
            continue;
        }
        if (afterZero && (u == 'x' || u == 'X')) {
            // Drop the "0" of the "0x" prefix; the following digits are kept.
            if (!digits.isEmpty()) {
                digits.chop(1);
            }
            afterZero = false;
            continue;
        }
        afterZero = false;
        digits.append(ch);
    }
    if (digits.isEmpty()) {
        return true;
    }
    QString bad;
    for (const QChar ch : digits) {
        const ushort u = ch.unicode();
        const bool hex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
        if (!hex) {
            if (!bad.contains(ch)) {
                bad.append(ch);
            }
        }
    }
    if (!bad.isEmpty()) {
        QStringList parts;
        QStringList sorted = bad.split(QString(), Qt::SkipEmptyParts);
        sorted.sort();
        for (const QString &part : sorted) {
            parts.append(QStringLiteral("'%1'").arg(part));
        }
        if (error != nullptr) {
            *error = QStringLiteral("invalid hex character(s): %1").arg(parts.join(QStringLiteral(", ")));
        }
        return false;
    }
    if (digits.size() % 2 != 0) {
        if (error != nullptr) {
            *error = QStringLiteral("odd number of hex digits");
        }
        return false;
    }
    QByteArray bytes = QByteArray::fromHex(digits.toLatin1());
    if (out != nullptr) {
        *out = bytes;
    }
    return true;
}

QString formatHex(const QByteArray &data)
{
    static const char digits[] = "0123456789ABCDEF";
    QString text;
    text.reserve(data.size() * 3);
    for (int i = 0; i < data.size(); ++i) {
        if (i > 0) {
            text.append(QLatin1Char(' '));
        }
        const uchar byte = static_cast<uchar>(data.at(i));
        text.append(QLatin1Char(digits[(byte >> 4) & 0x0F]));
        text.append(QLatin1Char(digits[byte & 0x0F]));
    }
    return text;
}

QString safeDecode(const QByteArray &data, const QString &encoding)
{
    return decodeText(data, encoding);
}

} // namespace egt::autotest
