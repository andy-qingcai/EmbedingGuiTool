#include "tools/plot/domain/ParserSpec.h"

#include "tools/plot/domain/LineParser.h"

#include <QRegularExpression>

#include <cmath>

namespace egt::plot {
namespace {
QRegularExpression numberPattern()
{
    static const QRegularExpression pattern(
        QStringLiteral("[-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?"));
    return pattern;
}

double leadingNumber(const QString &token, bool *ok)
{
    const auto match = numberPattern().match(token);
    if (!match.hasMatch()) {
        *ok = false;
        return 0;
    }
    bool parsed = false;
    const double value = match.captured().toDouble(&parsed);
    *ok = parsed && std::isfinite(value);
    return value;
}

QStringList splitDelimited(const QString &line, const QString &delimiter)
{
    if (delimiter.isEmpty()) {
        return line.contains(QLatin1Char(',')) ? line.split(QLatin1Char(','), Qt::SkipEmptyParts)
                                              : line.split(QRegularExpression(QStringLiteral("\\s+")),
                                                           Qt::SkipEmptyParts);
    }
    return line.split(delimiter, Qt::SkipEmptyParts);
}

quint64 patternCacheKey(const QString &pattern)
{
    return qHash(pattern);
}
} // namespace

bool ParserSpec::validate(QString *error) const
{
    auto fail = [error](const QString &message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (kind == ParseKind::Regex) {
        if (pattern.trimmed().isEmpty()) {
            return fail(QStringLiteral("正则表达式不能为空"));
        }
        const QRegularExpression expression(pattern);
        if (!expression.isValid()) {
            return fail(QStringLiteral("正则表达式无效：%1").arg(expression.errorString()));
        }
        QStringList names = expression.namedCaptureGroups();
        names.removeAll(QString());
        if (names.isEmpty()) {
            return fail(QStringLiteral("正则至少需要一个命名分组，例如 (?<temp>[\\d.]+)"));
        }
    }
    if (kind == ParseKind::Delimited && delimiter.size() > 8) {
        return fail(QStringLiteral("分隔符最多 8 个字符"));
    }
    return true;
}

QString ParserSpec::describe() const
{
    switch (kind) {
    case ParseKind::KeyValue:
        return QStringLiteral("key=value");
    case ParseKind::Delimited:
        return delimiter.isEmpty() ? QStringLiteral("自动分隔") : QStringLiteral("分隔符 %1").arg(delimiter);
    case ParseKind::Regex:
        return QStringLiteral("正则");
    case ParseKind::Auto:
        break;
    }
    return QStringLiteral("自动");
}

ParsedRow parseRow(const QByteArray &line, const ParserSpec &spec, double rowIndex)
{
    ParsedRow row;
    const QString text = QString::fromUtf8(line);
    if (spec.kind == ParseKind::KeyValue || spec.kind == ParseKind::Auto) {
        const QList<QPair<QString, double>> pairs = parseKeyValuePairs(line);
        if (!pairs.isEmpty()) {
            row.x = rowIndex;
            for (const auto &pair : pairs) {
                if (pair.first == QStringLiteral("t") || pair.first == QStringLiteral("time")
                    || pair.first == QStringLiteral("x")) {
                    row.x = pair.second;
                    row.hasExplicitX = true;
                } else {
                    row.values.append({pair.first, pair.second});
                }
            }
            return row;
        }
        if (spec.kind == ParseKind::KeyValue) {
            return row;
        }
    }

    if (spec.kind == ParseKind::Regex) {
        const QRegularExpression expression(spec.pattern);
        if (!expression.isValid()) {
            return row;
        }
        const auto match = expression.match(text);
        if (!match.hasMatch()) {
            return row;
        }
        QStringList names = expression.namedCaptureGroups();
        names.removeAll(QString());
        for (const QString &name : names) {
            const QString captured = match.captured(name);
            bool ok = false;
            const double value = leadingNumber(captured, &ok);
            if (!ok) {
                continue;
            }
            if (name == QStringLiteral("t") || name == QStringLiteral("time")
                || name == QStringLiteral("x")) {
                row.x = value;
                row.hasExplicitX = true;
            } else {
                row.values.append({name, value});
            }
        }
        if (!row.hasExplicitX) {
            row.x = rowIndex;
        }
        return row;
    }

    if (spec.kind == ParseKind::Delimited) {
        const QStringList columns = splitDelimited(text, spec.delimiter);
        if (columns.size() < 2) {
            return row;
        }
        bool ok = false;
        row.x = leadingNumber(columns.first(), &ok);
        if (!ok) {
            row.x = rowIndex;
        } else {
            row.hasExplicitX = true;
        }
        for (int index = 1; index < columns.size(); ++index) {
            const double value = leadingNumber(columns[index], &ok);
            if (ok) {
                row.values.append({QStringLiteral("ch%1").arg(index), value});
            }
        }
        return row;
    }

    // Auto fallback: numeric columns.
    const QList<double> columns = parseNumberColumns(line);
    if (columns.size() >= 2) {
        row.x = columns.first();
        row.hasExplicitX = true;
        for (int index = 1; index < columns.size(); ++index) {
            row.values.append({QStringLiteral("ch%1").arg(index), columns[index]});
        }
    }
    return row;
}

} // namespace egt::plot
