#include "tools/plot/domain/LineParser.h"

#include <QRegularExpression>

#include <cmath>

namespace egt::plot {

CaptureLine splitCapturePrefix(const QByteArray &line)
{
    static const QRegularExpression prefix(
        QStringLiteral("^\\[\\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2}(?:\\.\\d{1,9})?\\]"
                       "\\s+(RX|TX|SYS) ?"));
    const QString text = QString::fromUtf8(line);
    const auto match = prefix.match(text);
    if (!match.hasMatch()) {
        CaptureLine result;
        result.text = line;
        return result;
    }
    CaptureLine result;
    result.isCapture = true;
    result.received = match.captured(1) == QStringLiteral("RX");
    result.text = text.mid(match.capturedEnd()).toUtf8();
    return result;
}

QList<QPair<QString, double>> parseKeyValuePairs(const QByteArray &line)
{
    static const QRegularExpression pattern(
        QStringLiteral("([A-Za-z_][A-Za-z0-9_.-]*)\\s*[=:]\\s*"
                       "([-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?)"));
    QList<QPair<QString, double>> values;
    auto it = pattern.globalMatch(QString::fromUtf8(line));
    while (it.hasNext()) {
        const auto match = it.next();
        bool ok = false;
        const double value = match.captured(2).toDouble(&ok);
        if (ok && std::isfinite(value)) {
            values.append({match.captured(1), value});
        }
    }
    return values;
}

QMap<QString, double> parseKeyValues(const QByteArray &line)
{
    QMap<QString, double> values;
    for (const auto &pair : parseKeyValuePairs(line)) {
        values.insert(pair.first, pair.second);
    }
    return values;
}

QList<double> parseNumberColumns(const QByteArray &line)
{
    static const QRegularExpression pattern(
        QStringLiteral("[-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?"));
    QList<double> values;
    const QString text = QString::fromUtf8(line);
    auto it = pattern.globalMatch(text);
    while (it.hasNext() && values.size() < 32) {
        const auto match = it.next();
        bool ok = false;
        const double value = match.captured().toDouble(&ok);
        if (ok && std::isfinite(value)) {
            values.append(value);
        }
    }
    return values;
}

} // namespace egt::plot
