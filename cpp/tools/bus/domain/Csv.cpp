#include "tools/bus/domain/Csv.h"

#include <QSet>

#include <algorithm>
#include <cmath>
#include <utility>

namespace egt::bus {
namespace {

QString stripQuotes(const QString &text)
{
    QString value = text.trimmed();
    if (value.size() >= 2 && value.startsWith(QLatin1Char('"'))
        && value.endsWith(QLatin1Char('"'))) {
        value = value.mid(1, value.size() - 2);
        value.replace(QStringLiteral("\"\""), QStringLiteral("\""));
        value = value.trimmed();
    }
    return value;
}

QStringList splitCells(const QString &line)
{
    QStringList cells;
    for (const QString &cell : line.split(QLatin1Char(','))) {
        cells.append(cell.trimmed());
    }
    // Exports frequently end a line with a comma; that is not a column.
    if (!cells.isEmpty() && cells.last().isEmpty()) {
        cells.removeLast();
    }
    return cells;
}

bool isTimeHeader(const QString &cell)
{
    static const QSet<QString> names = {
        QStringLiteral("time"),
        QStringLiteral("t"),
        QStringLiteral("timestamp"),
        QStringLiteral("time [s]"),
        QStringLiteral("time[s]"),
        QStringLiteral("time (s)"),
        QStringLiteral("time(s)"),
        QStringLiteral("time_s"),
        QStringLiteral("seconds"),
        QStringLiteral("x"),
        QStringLiteral("时间"),
    };
    return names.contains(cell.trimmed().toLower());
}

bool isSkippable(const QString &trimmed)
{
    return trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))
        || trimmed.startsWith(QLatin1Char(';')) || trimmed.startsWith(QStringLiteral("//"));
}

QString lineError(qint64 line, const QString &detail)
{
    return QStringLiteral("第 %1 行：%2").arg(line).arg(detail);
}

} // namespace

CsvParseResult parseCaptureCsv(const QByteArray &data, const CsvLimits &limits)
{
    CsvParseResult result;
    if (limits.maxBytes >= 0 && data.size() > limits.maxBytes) {
        result.error = QStringLiteral("CSV 有 %1 字节，超过 %2 字节上限；请先裁剪")
                           .arg(data.size())
                           .arg(limits.maxBytes);
        return result;
    }

    QByteArray body = data;
    if (body.startsWith("\xEF\xBB\xBF")) { // UTF-8 BOM
        body.remove(0, 3);
    }
    if (body.trimmed().isEmpty()) {
        result.error = QStringLiteral("CSV 为空");
        return result;
    }

    bool headerSeen = false;
    QStringList channelNames;
    Capture capture;
    double previousTime = 0.0;
    bool hasPreviousTime = false;
    int dataRows = 0;
    qint64 lineNumber = 0;
    qsizetype offset = 0;

    while (offset <= body.size()) {
        if (limits.cancelled && (lineNumber % 1024) == 0 && limits.cancelled()) {
            result.cancelled = true;
            result.error = QStringLiteral("已取消读取");
            return result;
        }
        qsizetype end = body.indexOf('\n', offset);
        if (end < 0) {
            end = body.size();
        }
        QByteArray rawLine = body.mid(offset, end - offset);
        offset = end + 1;
        ++lineNumber;
        if (rawLine.endsWith('\r')) {
            rawLine.chop(1);
        }
        if (rawLine.size() > limits.maxLineLength) {
            result.error = lineError(lineNumber,
                                     QStringLiteral("行长度 %1 超过上限 %2 字节")
                                         .arg(rawLine.size())
                                         .arg(limits.maxLineLength));
            return result;
        }
        const QString line = QString::fromUtf8(rawLine);
        const QString trimmed = line.trimmed();
        if (isSkippable(trimmed)) {
            continue;
        }
        const QStringList cells = splitCells(line);

        if (!headerSeen) {
            if (cells.isEmpty() || !isTimeHeader(stripQuotes(cells.first()))) {
                result.error = lineError(
                    lineNumber,
                    QStringLiteral("第一列必须是时间列（Time / time / t），实际为“%1”")
                        .arg(cells.isEmpty() ? QString() : stripQuotes(cells.first())));
                return result;
            }
            if (cells.size() < 2) {
                result.error = lineError(lineNumber, QStringLiteral("表头只有时间列，没有通道列"));
                return result;
            }
            for (int index = 1; index < int(cells.size()); ++index) {
                channelNames.append(stripQuotes(cells.at(index)));
            }
            QString error;
            if (!capture.setChannels(channelNames, &error,
                                     CaptureLimits{limits.maxChannels, limits.maxRows,
                                                   limits.maxTransitions})) {
                result.error = lineError(lineNumber, error);
                return result;
            }
            headerSeen = true;
            continue;
        }

        if (cells.size() != int(channelNames.size()) + 1) {
            result.error = lineError(
                lineNumber,
                QStringLiteral("有 %1 列，表头是 %2 列（时间 + %3 个通道）")
                    .arg(cells.size())
                    .arg(channelNames.size() + 1)
                    .arg(channelNames.size()));
            return result;
        }

        const QString timeText = stripQuotes(cells.at(0));
        bool timeOk = false;
        const double time = timeText.toDouble(&timeOk);
        if (!timeOk || !std::isfinite(time)) {
            result.error = lineError(
                lineNumber, QStringLiteral("时间“%1”不是有效数字").arg(timeText));
            return result;
        }
        if (hasPreviousTime && time < previousTime) {
            result.error = lineError(
                lineNumber,
                QStringLiteral("时间 %1 小于上一行 %2（时间必须单调不减）")
                    .arg(QString::number(time, 'g', 12),
                         QString::number(previousTime, 'g', 12)));
            return result;
        }

        QVector<quint8> levels;
        levels.reserve(channelNames.size());
        for (int index = 1; index < int(cells.size()); ++index) {
            const QString valueText = stripQuotes(cells.at(index));
            bool valueOk = false;
            const double value = valueText.toDouble(&valueOk);
            if (!valueOk || !std::isfinite(value)) {
                result.error = lineError(
                    lineNumber,
                    QStringLiteral("第 %1 列（%2）的电平“%3”不是数字；数字通道只接受 0/1")
                        .arg(index + 1)
                        .arg(channelNames.value(index - 1), valueText));
                return result;
            }
            if (value != 0.0 && value != 1.0) {
                // A fractional value is the signature of a Saleae analog
                // export; saying "模拟量" is more useful than "不是 0/1".
                const bool fractional = value != std::floor(value);
                result.error = lineError(
                    lineNumber,
                    fractional
                        ? QStringLiteral(
                              "第 %1 列（%2）的值“%3”不是 0/1，看起来是模拟量；"
                              "总线分析只接受数字通道（Saleae 请导出 Digital）")
                              .arg(index + 1)
                              .arg(channelNames.value(index - 1), valueText)
                        : QStringLiteral("第 %1 列（%2）的电平“%3”不是 0/1")
                              .arg(index + 1)
                              .arg(channelNames.value(index - 1), valueText));
                return result;
            }
            levels.append(quint8(value != 0.0 ? 1 : 0));
        }

        QString error;
        if (!capture.appendRow(time, levels, &error)) {
            result.error = lineError(lineNumber, error);
            return result;
        }
        previousTime = time;
        hasPreviousTime = true;
        ++dataRows;
    }

    if (!headerSeen) {
        result.error = QStringLiteral("缺少表头：首行应为 Time, CH0, CH1, …");
        return result;
    }
    if (dataRows == 0) {
        result.warnings.append(QStringLiteral("CSV 只有表头，没有数据行"));
    }
    result.ok = true;
    result.capture = std::move(capture);
    return result;
}

} // namespace egt::bus
