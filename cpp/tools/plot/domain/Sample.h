#pragma once

#include <QList>
#include <QMetaType>

namespace egt::plot {

struct Sample {
    double x = 0;
    double y = 0;
};

struct SeriesBatch {
    int series = 0;
    QList<Sample> samples;
};

} // namespace egt::plot

Q_DECLARE_METATYPE(egt::plot::Sample)
Q_DECLARE_METATYPE(egt::plot::SeriesBatch)
Q_DECLARE_METATYPE(QList<egt::plot::SeriesBatch>)
