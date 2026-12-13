#include "tools/qlog/domain/QlogScanner.h"

namespace egt::qlog {
namespace {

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

int integerWidth(const QString &length, int longBytes)
{
    if (length == QLatin1String("ll") || length == QLatin1String("j")) {
        return 8;
    }
    if (length == QLatin1String("l") || length == QLatin1String("z")) {
        return longBytes;
    }
    return 4;
}

FieldType typeFor(QChar conversion, const QString &length, int longBytes)
{
    switch (conversion.unicode()) {
    case 'f':
    case 'F':
    case 'e':
    case 'E':
    case 'g':
    case 'G':
        return FieldType::F64;
    case 's':
        return FieldType::Str;
    case 'c':
        return FieldType::Char;
    case 'p':
        return FieldType::Ptr;
    default:
        break;
    }
    const int width = integerWidth(length, longBytes);
    switch (conversion.unicode()) {
    case 'd':
    case 'i':
        return width == 8 ? FieldType::I64 : FieldType::I32;
    case 'u':
    case 'x':
    case 'X':
    case 'o':
        return width == 8 ? FieldType::U64 : FieldType::U32;
    default:
        // Unknown or unsupported conversion: the firmware packs a 4-byte
        // integer (wire format §4.2), so the host consumes one too.
        return FieldType::I32;
    }
}

} // namespace

int fixedFieldWidth(FieldType type, const ProtocolConfig &config)
{
    switch (type) {
    case FieldType::I32:
    case FieldType::U32:
        return 4;
    case FieldType::I64:
    case FieldType::U64:
    case FieldType::F64:
        return 8;
    case FieldType::Char:
        // v2 (ADR-9): integer arguments always occupy 4 bytes; the display
        // keeps the low 8 bits.
        return 4;
    case FieldType::Ptr:
        return config.ptrBytes;
    case FieldType::Str:
        return -1;
    }
    return 4;
}

QVector<FieldType> scanTypes(const QString &format, int longBytes)
{
    QVector<FieldType> types;
    const int size = format.size();
    // Reading past the end behaves like C reading the terminating NUL: the
    // sentinel belongs to no character class, which is what keeps the loops
    // below from running away.
    const auto at = [&format, size](int index) -> QChar {
        if (index < 0 || index >= size) {
            return QChar(QChar::Null);
        }
        return format.at(index);
    };

    int index = 0;
    while (index < size) {
        if (format.at(index) != QLatin1Char('%')) {
            ++index;
            continue;
        }
        ++index; // consume '%'
        if (at(index) == QLatin1Char('%')) {
            ++index; // literal percent, no argument
            continue;
        }
        while (isFlag(at(index))) {
            ++index;
        }
        // '*' width is unsupported and treated as noise, exactly like the
        // reference scanner (it is not skipped here; it falls through to the
        // conversion check below).
        while (isDigit(at(index))) {
            ++index;
        }
        if (at(index) == QLatin1Char('.')) {
            ++index;
            while (isDigit(at(index))) {
                ++index;
            }
        }
        QString length;
        if (isLengthChar(at(index))) {
            if (at(index) == QLatin1Char('h') && at(index + 1) == QLatin1Char('h')) {
                length = QStringLiteral("hh");
                index += 2;
            } else if (at(index) == QLatin1Char('l') && at(index + 1) == QLatin1Char('l')) {
                length = QStringLiteral("ll");
                index += 2;
            } else {
                length = QString(at(index));
                ++index;
            }
        }
        const QChar conversion = at(index);
        if (conversion == QChar(QChar::Null)) {
            // Trailing lone '%': nothing to consume.
            break;
        }
        ++index;
        types.append(typeFor(conversion, length, longBytes));
    }
    return types;
}

} // namespace egt::qlog
