#include "tools/qlog/domain/QlogFormatter.h"

#include <QStringList>

#include <algorithm>
#include <cstdio>

namespace egt::qlog {
namespace {

const QString kMissing = QStringLiteral("<missing>");
/// Widths and precisions are clamped so a corrupt dictionary cannot ask a
/// single conversion for gigabytes of padding.
constexpr int kMaxFieldWidth = 1024;

bool isFlag(QChar character)
{
    switch (character.unicode()) {
    case '-':
    case '+':
    case ' ':
    case '#':
    case '0':
    case '\'':
        return true;
    default:
        return false;
    }
}

bool isDigit(QChar character)
{
    return character >= QLatin1Char('0') && character <= QLatin1Char('9');
}

bool isLengthChar(QChar character)
{
    switch (character.unicode()) {
    case 'h':
    case 'l':
    case 'j':
    case 'z':
    case 't':
        return true;
    default:
        return false;
    }
}

/// Rebuild a flags/width/precision string, clamping digit runs. `'` is
/// dropped because the standard library formatting here has no locale
/// grouping.
QString clampSpec(const QString &spec)
{
    QString out;
    int index = 0;
    const auto appendDigits = [&spec, &out, &index]() {
        const int start = index;
        while (index < spec.size() && isDigit(spec.at(index))) {
            ++index;
        }
        if (index == start) {
            return;
        }
        bool ok = false;
        int value = spec.mid(start, index - start).toInt(&ok);
        if (!ok || value > kMaxFieldWidth) {
            value = kMaxFieldWidth;
        }
        out += QString::number(value);
    };
    // The flags come first; '0' is a flag here, not the start of the width.
    while (index < spec.size()) {
        const QChar character = spec.at(index);
        if (character == QLatin1Char('-') || character == QLatin1Char('+')
            || character == QLatin1Char(' ') || character == QLatin1Char('#')
            || character == QLatin1Char('0')) {
            out += character;
            ++index;
            continue;
        }
        break;
    }
    appendDigits(); // width
    if (index < spec.size() && spec.at(index) == QLatin1Char('.')) {
        out += QLatin1Char('.');
        ++index;
        appendDigits(); // precision
    }
    return out;
}

struct SpecInfo {
    bool leftAligned = false;
    int width = 0;
    int precision = -1;
};

SpecInfo parseSpec(const QString &spec)
{
    SpecInfo info;
    int index = 0;
    while (index < spec.size() && !isDigit(spec.at(index)) && spec.at(index) != QLatin1Char('.')) {
        if (spec.at(index) == QLatin1Char('-')) {
            info.leftAligned = true;
        }
        ++index;
    }
    if (index < spec.size() && isDigit(spec.at(index))) {
        int end = index;
        while (end < spec.size() && isDigit(spec.at(end))) {
            ++end;
        }
        info.width = std::min(spec.mid(index, end - index).toInt(), kMaxFieldWidth);
        index = end;
    }
    if (index < spec.size() && spec.at(index) == QLatin1Char('.')) {
        ++index;
        int end = index;
        while (end < spec.size() && isDigit(spec.at(end))) {
            ++end;
        }
        info.precision = std::min(spec.mid(index, end - index).toInt(), kMaxFieldWidth);
    }
    return info;
}

QString padText(const QString &text, const SpecInfo &spec)
{
    QString result = text;
    if (spec.precision >= 0 && result.size() > spec.precision) {
        result.truncate(spec.precision);
    }
    if (spec.width > result.size()) {
        const QString padding(spec.width - result.size(), QLatin1Char(' '));
        result = spec.leftAligned ? result + padding : padding + result;
    }
    return result;
}

/// The conversion's length modifier picks the C argument type; the caller
/// always hands over the matching type so no varargs promotion is assumed.
template <typename T>
QByteArray formatScalar(const QByteArray &cFormat, T value)
{
    char buffer[128];
    const int needed = std::snprintf(buffer, sizeof(buffer), cFormat.constData(), value);
    if (needed < 0) {
        return {};
    }
    if (needed < int(sizeof(buffer))) {
        return QByteArray(buffer, needed);
    }
    QByteArray out(needed + 1, '\0');
    std::snprintf(out.data(), size_t(needed + 1), cFormat.constData(), value);
    out.resize(needed);
    return out;
}

QString lengthTag(FieldType type)
{
    switch (type) {
    case FieldType::I64:
    case FieldType::U64:
    case FieldType::Ptr:
        return QStringLiteral("ll");
    default:
        return {};
    }
}

bool isUnsignedType(FieldType type)
{
    return type == FieldType::U32 || type == FieldType::U64 || type == FieldType::Ptr;
}

QChar normalizeConversion(QChar conversion, FieldType type)
{
    switch (conversion.unicode()) {
    case 'x':
    case 'X':
    case 'o':
    case 'f':
    case 'F':
    case 'e':
    case 'E':
    case 'g':
    case 'G':
        return conversion;
    case 'd':
    case 'i':
    case 'u':
        return isUnsignedType(type) ? QLatin1Char('u') : QLatin1Char('d');
    default:
        return isUnsignedType(type) ? QLatin1Char('u') : QLatin1Char('d');
    }
}

QString formatValue(const Value &value, QChar conversion, const QString &spec,
                    int ptrBytes)
{
    if (conversion == QLatin1Char('p')) {
        const int digits = std::max(ptrBytes, 1) * 2;
        return QStringLiteral("0x")
            + QString::number(value.unsignedValue, 16).rightJustified(digits, QLatin1Char('0'));
    }
    if (conversion == QLatin1Char('s')) {
        return padText(value.text, parseSpec(spec));
    }
    if (conversion == QLatin1Char('c')) {
        const ushort code = ushort(value.unsignedValue & 0xFF);
        return padText(QString(QChar(code)), parseSpec(spec));
    }

    const QChar cConversion = normalizeConversion(conversion, value.type);
    QByteArray cFormat("%");
    cFormat += clampSpec(spec).toLatin1();
    cFormat += lengthTag(value.type).toLatin1();
    cFormat += char(cConversion.unicode());

    switch (value.type) {
    case FieldType::I32:
        return QString::fromLatin1(formatScalar(cFormat, int(value.signedValue)));
    case FieldType::I64:
        return QString::fromLatin1(
            formatScalar(cFormat, static_cast<long long>(value.signedValue)));
    case FieldType::U32:
        return QString::fromLatin1(
            formatScalar(cFormat, static_cast<unsigned int>(value.unsignedValue)));
    case FieldType::U64:
    case FieldType::Ptr:
        return QString::fromLatin1(
            formatScalar(cFormat, static_cast<unsigned long long>(value.unsignedValue)));
    case FieldType::F64:
        return QString::fromLatin1(formatScalar(cFormat, value.realValue));
    case FieldType::Char:
        return QString::fromLatin1(formatScalar(cFormat, int(value.unsignedValue & 0xFF)));
    case FieldType::Str:
        return padText(value.text, parseSpec(spec));
    }
    return {};
}

} // namespace

QString formatTimestamp(quint64 milliseconds)
{
    const quint64 totalSeconds = milliseconds / 1000;
    const quint64 millis = milliseconds % 1000;
    const quint64 hours = totalSeconds / 3600;
    const quint64 minutes = (totalSeconds / 60) % 60;
    const quint64 seconds = totalSeconds % 60;
    return QStringLiteral("%1:%2:%3.%4")
        .arg(hours, 2, 10, QLatin1Char('0'))
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(seconds, 2, 10, QLatin1Char('0'))
        .arg(millis, 3, 10, QLatin1Char('0'));
}

QString formatMessage(const QString &formatText, const QVector<Value> &values,
                      const ProtocolConfig &config)
{
    QString out;
    const int size = formatText.size();
    const auto at = [&formatText, size](int index) -> QChar {
        if (index < 0 || index >= size) {
            return QChar(QChar::Null);
        }
        return formatText.at(index);
    };

    int index = 0;
    int consumed = 0;
    while (index < size) {
        if (formatText.at(index) != QLatin1Char('%')) {
            out += formatText.at(index);
            ++index;
            continue;
        }
        int cursor = index + 1;
        if (cursor >= size) { // trailing lone '%'
            out += QLatin1Char('%');
            break;
        }
        if (formatText.at(cursor) == QLatin1Char('%')) {
            out += QLatin1Char('%');
            index = cursor + 1;
            continue;
        }

        QString spec;
        while (at(cursor).unicode() != 0 && isFlag(at(cursor))) {
            if (at(cursor) != QLatin1Char('\'')) {
                spec += at(cursor);
            }
            ++cursor;
        }
        // A '*' width is unsupported; it is dropped and the digits behind it
        // do not change the wire width (the scanner treats it the same way).
        if (at(cursor) == QLatin1Char('*')) {
            ++cursor;
        }
        while (at(cursor).unicode() != 0 && isDigit(at(cursor))) {
            spec += at(cursor);
            ++cursor;
        }
        if (at(cursor) == QLatin1Char('.')) {
            spec += QLatin1Char('.');
            ++cursor;
            if (at(cursor) == QLatin1Char('*')) {
                ++cursor;
            }
            while (at(cursor).unicode() != 0 && isDigit(at(cursor))) {
                spec += at(cursor);
                ++cursor;
            }
        }
        while (at(cursor).unicode() != 0 && isLengthChar(at(cursor))) {
            ++cursor;
        }
        const QChar conversion = at(cursor);
        const int next = conversion.unicode() == 0 ? size : cursor + 1;

        if (consumed >= values.size()) {
            out += kMissing;
        } else {
            out += formatValue(values.at(consumed), conversion, spec, config.ptrBytes);
            ++consumed;
        }
        index = next;
    }
    return out;
}

QString formatRecord(Severity severity, const QString &formatText,
                     const QVector<Value> &values, std::optional<quint64> timestamp,
                     const ProtocolConfig &config)
{
    const QString message = formatMessage(formatText, values, config);
    const QString decorated = severityName(severity) + QLatin1Char(' ') + message;
    if (!timestamp.has_value()) {
        return decorated;
    }
    return QStringLiteral("[%1] ").arg(formatTimestamp(*timestamp)) + decorated;
}

} // namespace egt::qlog
