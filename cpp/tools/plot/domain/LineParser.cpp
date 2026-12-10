#include "tools/plot/domain/LineParser.h"

#include <QRegularExpression>

#include <cmath>

namespace egt::plot {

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
