#include "tools/plot/domain/ParserSpec.h"

#include "tools/plot/domain/LineParser.h"

#include <QRegularExpression>
#include <QStringList>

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

QString printfNumberPattern(bool integer)
{
    return integer ? QStringLiteral("([-+]?(?:0[xX][0-9A-Fa-f]+|\\d+))")
                   : QStringLiteral("([-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?)");
}

QString printfToRegex(const QString &format, int *conversions)
{
    QString regex = QStringLiteral("^");
    for (int index = 0; index < format.size(); ++index) {
        const QChar ch = format.at(index);
        if (ch != QLatin1Char('%')) {
            if (ch.isSpace()) {
                regex += QStringLiteral("\\s+");
            } else {
                regex += QRegularExpression::escape(QString(ch));
            }
            continue;
        }
        if (index + 1 < format.size() && format.at(index + 1) == QLatin1Char('%')) {
            regex += QLatin1Char('%');
            ++index;
            continue;
        }
        int cursor = index + 1;
        while (cursor < format.size()
               && QStringLiteral("-+ 0#").contains(format.at(cursor))) {
            ++cursor;
        }
        while (cursor < format.size() && format.at(cursor).isDigit()) {
            ++cursor;
        }
        if (cursor < format.size() && format.at(cursor) == QLatin1Char('.')) {
            ++cursor;
            while (cursor < format.size() && format.at(cursor).isDigit()) {
                ++cursor;
            }
        }
        while (cursor < format.size()
               && QStringLiteral("hhlljztL").contains(format.at(cursor))) {
            ++cursor;
        }
        if (cursor >= format.size()) {
            break;
        }
        const QChar conversion = format.at(cursor);
        if (conversion == QLatin1Char('f') || conversion == QLatin1Char('F')
            || conversion == QLatin1Char('e') || conversion == QLatin1Char('E')
            || conversion == QLatin1Char('g') || conversion == QLatin1Char('G')
            || conversion == QLatin1Char('a') || conversion == QLatin1Char('A')) {
            regex += printfNumberPattern(false);
            ++(*conversions);
        } else if (QStringLiteral("diuoxX").contains(conversion)) {
            regex += printfNumberPattern(true);
            ++(*conversions);
        } else if (conversion == QLatin1Char('s')) {
            regex += QStringLiteral("(\\S+)");
            ++(*conversions);
        } else if (conversion == QLatin1Char('c')) {
            regex += QStringLiteral("(.)");
            ++(*conversions);
        } else {
            regex += QStringLiteral("(.*)");
            ++(*conversions);
        }
        index = cursor;
    }
    regex += QLatin1Char('$');
    return regex;
}

struct PrintfRule {
    QString label;
    QString format;
    QStringList fieldNames;
    QRegularExpression regex;
};

QList<PrintfRule> printfRules(const QString &source, QString *error)
{
    QList<PrintfRule> rules;
    for (const QString &rawLine : source.split(QLatin1Char('\n'))) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        QString rest = line;
        PrintfRule rule;
        const int separator = rest.indexOf(QStringLiteral("::"));
        if (separator >= 0) {
            rule.label = rest.left(separator).trimmed();
            rest = rest.mid(separator + 2).trimmed();
        }
        const int namesAt = rest.indexOf(QLatin1Char('|'));
        if (namesAt >= 0) {
            const QString names = rest.mid(namesAt + 1).trimmed();
            rule.fieldNames = names.split(QRegularExpression(QStringLiteral("[,\\s]+")),
                                          Qt::SkipEmptyParts);
            rest = rest.left(namesAt).trimmed();
        }
        rule.format = rest;
        if (rule.format.isEmpty()) {
            if (error != nullptr) {
                *error = QStringLiteral("printf 规则缺少格式：%1").arg(line);
            }
            return {};
        }
        int conversions = 0;
        const QString pattern = printfToRegex(rule.format, &conversions);
        if (conversions == 0) {
            if (error != nullptr) {
                *error = QStringLiteral("printf 规则没有可取出的字段：%1").arg(rule.format);
            }
            return {};
        }
        rule.regex = QRegularExpression(pattern);
        if (!rule.regex.isValid()) {
            if (error != nullptr) {
                *error = QStringLiteral("printf 规则无法转换成正则：%1").arg(rule.format);
            }
            return {};
        }
        rules.append(rule);
    }
    if (rules.isEmpty() && error != nullptr) {
        *error = QStringLiteral("至少需要一条 printf 规则");
    }
    return rules;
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
    if (kind == ParseKind::Printf) {
        QString printfError;
        if (printfRules(pattern, &printfError).isEmpty()) {
            return fail(printfError);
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
    case ParseKind::Printf:
        return QStringLiteral("printf");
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

    if (spec.kind == ParseKind::Printf) {
        static thread_local QHash<QString, QList<PrintfRule>> cache;
        const auto cached = cache.constFind(spec.pattern);
        QList<PrintfRule> rules;
        if (cached != cache.constEnd()) {
            rules = *cached;
        } else {
            rules = printfRules(spec.pattern, nullptr);
            cache.insert(spec.pattern, rules);
        }
        for (const PrintfRule &rule : rules) {
            const auto match = rule.regex.match(text);
            if (!match.hasMatch()) {
                continue;
            }
            row.x = rowIndex;
            QStringList names = rule.fieldNames;
            for (int field = 1; field <= match.lastCapturedIndex(); ++field) {
                bool ok = false;
                QString captured = match.captured(field);
                if (captured.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
                    const double value = captured.mid(2).toLongLong(&ok, 16);
                    if (!ok) {
                        continue;
                    }
                    captured = QString::number(value, 'g', 17);
                }
                const double value = captured.toDouble(&ok);
                if (!ok || !std::isfinite(value)) {
                    continue;
                }
                const QString name = field <= names.size()
                    ? names.at(field - 1)
                    : QStringLiteral("%1%2")
                          .arg(rule.label.isEmpty() ? QStringLiteral("f")
                                                    : rule.label + QLatin1Char('.'))
                          .arg(field);
                if (name == QStringLiteral("t") || name == QStringLiteral("time")
                    || name == QStringLiteral("x")) {
                    row.x = value;
                    row.hasExplicitX = true;
                } else {
                    row.values.append({name, value});
                }
            }
            return row;
        }
        return row;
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
