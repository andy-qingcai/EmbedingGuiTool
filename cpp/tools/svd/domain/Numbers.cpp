#include "tools/svd/domain/Numbers.h"

#include <QRegularExpression>

#include <limits>

namespace egt::svd {
namespace {

std::optional<quint64> fail(QString *error, const QString &text)
{
    if (error != nullptr) {
        *error = QStringLiteral("无法解析整数“%1”").arg(text);
    }
    return std::nullopt;
}

} // namespace

std::optional<quint64> parseSvdInteger(QStringView text, QString *error)
{
    const QString value = text.toString().trimmed();
    if (value.isEmpty()) {
        return std::nullopt;
    }

    bool ok = false;
    quint64 parsed = 0;

    if (value.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
        const QString digits = value.mid(2);
        if (digits.isEmpty()) {
            return fail(error, value);
        }
        parsed = digits.toULongLong(&ok, 16);
        if (!ok) {
            return fail(error, value);
        }
        return parsed;
    }

    if (value.startsWith(QStringLiteral("0b"), Qt::CaseInsensitive)) {
        const QString digits = value.mid(2);
        if (digits.isEmpty()) {
            return fail(error, value);
        }
        for (const QChar digit : digits) {
            if (digit != QLatin1Char('0') && digit != QLatin1Char('1')) {
                return fail(error, value);
            }
            if (parsed > (std::numeric_limits<quint64>::max() >> 1)) {
                return fail(error, value);
            }
            parsed = (parsed << 1) | (digit == QLatin1Char('1') ? quint64(1) : quint64(0));
        }
        return parsed;
    }

    // VHDL style: <base>#<digits>#.
    static const QRegularExpression vhdl(
        QStringLiteral("^(\\d{1,2})#([0-9A-Za-z]+)#$"));
    const QRegularExpressionMatch match = vhdl.match(value);
    if (match.hasMatch()) {
        const int base = match.captured(1).toInt(&ok);
        if (!ok || base < 2 || base > 36) {
            return fail(error, value);
        }
        parsed = match.captured(2).toULongLong(&ok, base);
        if (!ok) {
            return fail(error, value);
        }
        return parsed;
    }

    // SVD values are non-negative; a sign is a malformed file.
    if (value.startsWith(QLatin1Char('-')) || value.startsWith(QLatin1Char('+'))) {
        return fail(error, value);
    }
    parsed = value.toULongLong(&ok, 10);
    if (!ok) {
        return fail(error, value);
    }
    return parsed;
}

QString formatHexValue(quint64 value, int bits)
{
    const int width = qBound(1, (bits + 3) / 4, 16);
    const QString digits =
        QString::number(value, 16).rightJustified(width, QLatin1Char('0')).toUpper();
    return QStringLiteral("0x") + digits;
}

} // namespace egt::svd
