#pragma once

#include <QList>
#include <QMetaType>
#include <QString>

namespace egt::plot {

struct Sample {
    double x = 0;
    double y = 0;
};

struct SeriesBatch {
    int series = 0;
    QList<Sample> samples;
    QString name;
    QString sourceId;
    /// This batch starts after a known gap (queue/text-buffer overflow or a
    /// source discontinuity). A consumer must break the line here.
    bool gap = false;
};

} // namespace egt::plot

Q_DECLARE_METATYPE(egt::plot::Sample)
Q_DECLARE_METATYPE(egt::plot::SeriesBatch)
Q_DECLARE_METATYPE(QList<egt::plot::SeriesBatch>)
