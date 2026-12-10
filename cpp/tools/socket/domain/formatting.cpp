#include "tools/socket/domain/formatting.h"

#include "tools/socket/domain/errors.h"

#include <QDateTime>
#include <QSet>

#include <algorithm>

namespace egt::socket {
namespace {

bool isHexDigit(QChar character)
{
    const ushort value = character.unicode();
    return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')
        || (value >= 'A' && value <= 'F');
}

bool isSeparator(QChar character)
{
    return character.isSpace() || character == QLatin1Char(',') || character == QLatin1Char(';')
        || character == QLatin1Char(':') || character == QLatin1Char('-');
}

} // namespace

QString displayFormatLabel(DisplayFormat format)
{
    switch (format) {
    case DisplayFormat::Text:
        return QStringLiteral("文本");
    case DisplayFormat::Hex:
        return QStringLiteral("HEX");
    case DisplayFormat::Mixed:
        return QStringLiteral("混合");
    }
    return {};
}

QString formatTimestamp(qint64 timestampNs)
{
    const qint64 milliseconds = std::max<qint64>(timestampNs, 0) / 1'000'000;
    return QDateTime::fromMSecsSinceEpoch(milliseconds).toString(QStringLiteral("HH:mm:ss.zzz"));
}

QString formatMessage(const NetMessage &message, DisplayFormat format, bool showTimestamp)
{
    QString body;
    if (message.direction() == Direction::Sys) {
        body = message.text();
    } else if (format == DisplayFormat::Hex) {
        body = message.hex();
    } else if (format == DisplayFormat::Mixed) {
        body = QStringLiteral("%1  |  %2").arg(message.text(), message.hex());
    } else {
        body = message.text();
    }
    const QString prefix =
        showTimestamp ? QStringLiteral("[%1] ").arg(formatTimestamp(message.timestampNs())) : QString();
    return prefix + directionLabel(message.direction()).leftJustified(3, QLatin1Char(' '))
        + QLatin1Char(' ') + body;
}

QString formatHex(const QByteArray &data, QChar separator)
{
    const QString digits = QString::fromLatin1(data.toHex()).toUpper();
    if (separator.isNull()) {
        return digits;
    }
    QString result;
    result.reserve(digits.size() + digits.size() / 2);
    for (qsizetype index = 0; index < digits.size(); index += 2) {
        if (index > 0) {
            result.append(separator);
        }
        result.append(digits.mid(index, 2));
    }
    return result;
}

QByteArray parseHex(const QString &text)
{
    QString cleaned;
    cleaned.reserve(text.size());
    for (qsizetype index = 0; index < text.size(); ++index) {
        const QChar character = text.at(index);
        if (isSeparator(character)) {
            continue;
        }
        if (character == QLatin1Char('0') && index + 1 < text.size()
            && (text.at(index + 1) == QLatin1Char('x') || text.at(index + 1) == QLatin1Char('X'))) {
            ++index; // skip the "0x" prefix
            continue;
        }
        cleaned.append(character);
    }
    if (cleaned.isEmpty()) {
        return {};
    }
    QSet<QChar> invalid;
    for (const QChar character : cleaned) {
        if (!isHexDigit(character)) {
            invalid.insert(character);
        }
    }
    if (!invalid.isEmpty()) {
        QStringList names;
        for (const QChar character : invalid) {
            names.append(QStringLiteral("'%1'").arg(character));
        }
        names.sort();
        throw HexFormatError(
            QStringLiteral("invalid hex character(s): %1").arg(names.join(QStringLiteral(", ")))
                .toStdString());
    }
    if (cleaned.size() % 2 != 0) {
        throw HexFormatError("odd number of hex digits");
    }
    return QByteArray::fromHex(cleaned.toLatin1());
}

} // namespace egt::socket
