#pragma once

#include "tools/plot/domain/ParserSpec.h"
#include "tools/plot/domain/Sample.h"

#include <QMap>
#include <QObject>
#include <QString>

namespace egt::plot {

/// Reads a text file and parses numeric rows off the GUI thread. File sources
/// are bounded to 64 MiB; serial capture `.log` prefixes are stripped and
/// TX/SYS lines skipped.
class PlotFileWorker : public QObject {
    Q_OBJECT
public:
    explicit PlotFileWorker(QObject *parent = nullptr);

public slots:
    void load(const QString &path, const egt::plot::ParserSpec &spec);

signals:
    void batchReady(const QList<egt::plot::SeriesBatch> &batches);
    void finished(bool ok, const QString &message, quint64 lines, quint64 points);

private:
    void flushSeries(const QMap<int, QList<Sample>> &series);

    QMap<int, QString> m_seriesNames;
};

} // namespace egt::plot
