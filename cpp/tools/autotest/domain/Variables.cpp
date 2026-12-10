#include "tools/autotest/domain/Variables.h"

#include "tools/autotest/domain/Hex.h"
#include "tools/autotest/domain/TextCodec.h"

#include <QRegularExpression>

#include <cmath>

namespace egt::autotest {
namespace {

const QRegularExpression &placeholderRegex()
{
    static const QRegularExpression regex(
        QStringLiteral("\\{\\{\\s*([A-Za-z_][A-Za-z0-9_]*)\\s*\\}\\}"));
    return regex;
}

QString numberText(double value)
{
    if (std::isfinite(value) && std::floor(value) == value && std::abs(value) < 1e15) {
        return QString::number(static_cast<qint64>(value));
    }
    return QString::number(value, 'g', 15);
}

QString pythonString(const QJsonValue &value)
{
    if (value.isString()) {
        return value.toString();
    }
    if (value.isBool()) {
        return value.toBool() ? QStringLiteral("True") : QStringLiteral("False");
    }
    if (value.isDouble()) {
        return numberText(value.toDouble());
    }
    if (value.isNull()) {
        return QStringLiteral("None");
    }
    return QString();
}

int integerFormatSize(const QString &format)
{
    if (format == QStringLiteral("u8")) {
        return 1;
    }
    if (format == QStringLiteral("u32be") || format == QStringLiteral("u32le")
        || format == QStringLiteral("s32be") || format == QStringLiteral("s32le")) {
        return 4;
    }
    return 2;
}

qint64 parseNumberBytes(const QString &format, const QByteArray &raw)
{
    const int size = integerFormatSize(format);
    if (raw.size() < size) {
        throw ValueFormatError(
            QStringLiteral("要按 %1 解释，但只有 %2 字节")
                .arg(format)
                .arg(raw.size())
                .toStdString());
    }
    const bool littleEndian = format.endsWith(QStringLiteral("le"));
    quint32 value = 0;
    if (littleEndian) {
        for (int i = 0; i < size; ++i) {
            value |= static_cast<quint32>(static_cast<quint8>(raw.at(i))) << (8 * i);
        }
    } else {
        for (int i = 0; i < size; ++i) {
            value = (value << 8) | static_cast<quint8>(raw.at(i));
        }
    }
    if (format == QStringLiteral("u8")) {
        return static_cast<qint64>(value);
    }
    if (format.startsWith(QLatin1Char('s'))) {
        if (size == 4) {
            return static_cast<qint32>(value);
        }
        return static_cast<qint16>(value);
    }
    return static_cast<qint64>(value);
}

qint64 parseNumberText(const QString &text)
{
    const QString trimmed = text.trimmed();
    bool ok = false;
    const qint64 decimal = trimmed.toLongLong(&ok, 10);
    if (ok) {
        return decimal;
    }
    const qint64 prefixed = trimmed.toLongLong(&ok, 0);
    if (ok) {
        return prefixed;
    }
    throw ValueFormatError(QStringLiteral("「%1」不是整数").arg(text).toStdString());
}

QString substitute(const QString &text, const QHash<QString, SavedValue> &variables,
                   bool rawBytes)
{
    QString result;
    int last = 0;
    QRegularExpressionMatchIterator it = placeholderRegex().globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        result += text.mid(last, match.capturedStart() - last);
        const QString name = match.captured(1);
        const auto found = variables.constFind(name);
        if (found == variables.constEnd()) {
            throw VariableLookupError(
                QStringLiteral("变量 '%1' 还没有值").arg(name).toStdString());
        }
        if (rawBytes) {
            if (!found->raw.has_value()) {
                throw VariableLookupError(
                    QStringLiteral("变量 '%1' 没有原始字节，不能用于 send_hex")
                        .arg(name)
                        .toStdString());
            }
            result += formatHex(*found->raw);
        } else {
            result += found->text;
        }
        last = match.capturedEnd();
    }
    result += text.mid(last);
    return result;
}

} // namespace

SavedValue extractValue(const SaveSpec &save, const QByteArray &received,
                        const QString &encoding)
{
    if (save.regex.has_value()) {
        const QString text = decodeText(received, encoding);
        const QRegularExpressionMatch match = save.regex->match(text);
        if (!match.hasMatch()) {
            throw ValueFormatError(
                QStringLiteral("回复里没有匹配 save_regex 的内容").toStdString());
        }
        SavedValue value;
        value.text = match.captured(1);
        if (save.integerFormat.has_value()) {
            value.number = static_cast<double>(parseNumberText(value.text));
        }
        return value;
    }
    const qint64 start = save.hexOffset.value_or(0);
    const qint64 length = save.hexLength.value_or(0);
    if (start < 0 || start > received.size() || length > received.size() - start) {
        throw ValueFormatError(
            QStringLiteral("回复只有 %1 字节，取不到 %2:%3")
                .arg(received.size())
                .arg(start)
                .arg(length)
                .toStdString());
    }
    const QByteArray raw = received.mid(static_cast<int>(start), static_cast<int>(length));
    SavedValue value;
    value.text = formatHex(raw);
    value.raw = raw;
    if (save.integerFormat.has_value()) {
        value.number = static_cast<double>(parseNumberBytes(*save.integerFormat, raw));
    }
    return value;
}

QString substituteText(const QString &text, const QHash<QString, SavedValue> &variables)
{
    return substitute(text, variables, false);
}

QString substituteHex(const QString &text, const QHash<QString, SavedValue> &variables)
{
    return substitute(text, variables, true);
}

QByteArray parseHexTemplate(const QString &text)
{
    QByteArray bytes;
    QString error;
    if (!parseHex(text, &bytes, &error)) {
        throw ValueFormatError(
            QStringLiteral("发送 HEX 格式错误：%1").arg(error).toStdString());
    }
    return bytes;
}

void checkAssertions(const SaveSpec &save, const SavedValue &value,
                     const std::optional<double> &minimum,
                     const std::optional<double> &maximum,
                     const std::optional<double> &equals)
{
    if (!value.number.has_value()) {
        throw ValueFormatError(QStringLiteral("变量「%1」没有数值，无法做范围判断")
                                   .arg(save.name)
                                   .toStdString());
    }
    const double number = *value.number;
    if (minimum.has_value() && number < *minimum) {
        throw ValueFormatError(QStringLiteral("变量「%1」=%2 < min=%3")
                                   .arg(save.name, numberText(number), numberText(*minimum))
                                   .toStdString());
    }
    if (maximum.has_value() && number > *maximum) {
        throw ValueFormatError(QStringLiteral("变量「%1」=%2 > max=%3")
                                   .arg(save.name, numberText(number), numberText(*maximum))
                                   .toStdString());
    }
    if (equals.has_value() && number != *equals) {
        throw ValueFormatError(QStringLiteral("变量「%1」=%2 != %3")
                                   .arg(save.name, numberText(number), numberText(*equals))
                                   .toStdString());
    }
}

bool conditionHolds(const Condition &condition, const QHash<QString, SavedValue> &variables)
{
    const auto found = variables.constFind(condition.var);
    if (condition.op == QStringLiteral("exists")) {
        return found != variables.constEnd();
    }
    if (condition.op == QStringLiteral("not_exists")) {
        return found == variables.constEnd();
    }
    if (found == variables.constEnd()) {
        throw VariableLookupError(QStringLiteral("条件引用的变量 '%1' 还没有值")
                                      .arg(condition.var)
                                      .toStdString());
    }
    const SavedValue &value = *found;
    if (condition.op == QStringLiteral(">") || condition.op == QStringLiteral("<")
        || condition.op == QStringLiteral(">=") || condition.op == QStringLiteral("<=")) {
        if (!value.number.has_value()) {
            throw ValueFormatError(QStringLiteral("变量「%1」没有数值，不能做 %2 比较")
                                       .arg(condition.var, condition.op)
                                       .toStdString());
        }
        const double left = *value.number;
        const double right = condition.value.toDouble();
        if (condition.op == QStringLiteral(">")) {
            return left > right;
        }
        if (condition.op == QStringLiteral("<")) {
            return left < right;
        }
        if (condition.op == QStringLiteral(">=")) {
            return left >= right;
        }
        return left <= right;
    }
    bool equal = false;
    const bool numericRight = condition.value.isDouble();
    if (value.number.has_value() && numericRight) {
        equal = *value.number == condition.value.toDouble();
    } else {
        equal = value.text == pythonString(condition.value);
    }
    return condition.op == QStringLiteral("==") ? equal : !equal;
}

} // namespace egt::autotest
