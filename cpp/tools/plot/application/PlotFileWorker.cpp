#include "tools/plot/application/PlotFileWorker.h"

#include "tools/plot/domain/LineParser.h"

#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QMetaType>

namespace egt::plot {
namespace {
constexpr qint64 kMaxFileBytes = 64LL * 1024 * 1024;
constexpr int kChunkBytes = 64 * 1024;
constexpr int kMaxLines = 2000000;
}

PlotFileWorker::PlotFileWorker(QObject *parent) : QObject(parent) {}

void PlotFileWorker::load(const QString &path)
{
    qRegisterMetaType<QList<egt::plot::SeriesBatch>>("QList<egt::plot::SeriesBatch>");
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        emit finished(false, QStringLiteral("文件不存在：%1").arg(path), 0, 0);
        return;
    }
    if (info.size() > kMaxFileBytes) {
        emit finished(false, QStringLiteral("文件超过 64 MiB，拒绝载入"), 0, 0);
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        emit finished(false, QStringLiteral("无法打开文件：%1").arg(file.errorString()), 0, 0);
        return;
    }
    QByteArray buffer;
    QMap<int, QList<Sample>> series;
    QMap<QString, int> seriesByName;
    int nextSeries = 0;
    double rowIndex = 0;
    quint64 lines = 0;
    quint64 points = 0;
    int lineBudget = kMaxLines;
    while (!file.atEnd() && lineBudget > 0) {
        buffer.append(file.read(kChunkBytes));
        int start = 0;
        while (true) {
            const int newline = buffer.indexOf('\n', start);
            if (newline < 0) {
                break;
            }
            const QByteArray line = buffer.mid(start, newline - start).trimmed();
            start = newline + 1;
            ++lines;
            --lineBudget;
            const CaptureLine capture = splitCapturePrefix(line);
            if (capture.isCapture && !capture.received) {
                continue;
            }
            const QMap<QString, double> pairs = parseKeyValues(capture.text);
            if (!pairs.isEmpty()) {
                const double x = pairs.value(QStringLiteral("t"),
                                             pairs.value(QStringLiteral("time"),
                                                         pairs.value(QStringLiteral("x"),
                                                                     rowIndex)));
                for (auto pair = pairs.cbegin(); pair != pairs.cend(); ++pair) {
                    if (pair.key() == QStringLiteral("t") || pair.key() == QStringLiteral("time")
                        || pair.key() == QStringLiteral("x")) {
                        continue;
                    }
                    int index = seriesByName.value(pair.key(), -1);
                    if (index < 0 && nextSeries < 8) {
                        index = nextSeries++;
                        seriesByName.insert(pair.key(), index);
                    }
                    if (index >= 0) {
                        series[index].append(Sample{x, pair.value()});
                        ++points;
                    }
                }
                ++rowIndex;
                continue;
            }
            const QList<double> columns = parseNumberColumns(capture.text);
            if (columns.size() < 2) {
                continue;
            }
            const double x = columns.first();
            for (int index = 1; index < columns.size() && index <= 8; ++index) {
                series[index - 1].append(Sample{x, columns[index]});
                ++points;
            }
            if (series.size() > 0 && series.first().size() >= 20000) {
                flushSeries(series);
                series.clear();
            }
            if (lineBudget <= 0) {
                break;
            }
        }
        buffer.remove(0, start);
    }
    flushSeries(series);
    if (lineBudget <= 0) {
        emit finished(false, QStringLiteral("文件已解析 %1 行（达到上限），后续未载入").arg(lines),
                       lines, points);
        return;
    }
    emit finished(true, QStringLiteral("已载入 %1 行 / %2 点").arg(lines).arg(points), lines,
                  points);
}

void PlotFileWorker::flushSeries(const QMap<int, QList<Sample>> &series)
{
    QList<SeriesBatch> batches;
    for (auto it = series.cbegin(); it != series.cend(); ++it) {
        if (!it.value().isEmpty()) {
            batches.append(SeriesBatch{it.key(), it.value()});
        }
    }
    if (!batches.isEmpty()) {
        emit batchReady(batches);
    }
}

} // namespace egt::plot
