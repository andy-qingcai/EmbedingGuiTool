#pragma once

#include <QMetaType>
#include <QVector>

namespace egt::heatmap {

struct FrameData {
    qint64 timestampNs = 0;
    int rows = 0;
    int cols = 0;
    QVector<double> cells;
};

} // namespace egt::heatmap

Q_DECLARE_METATYPE(egt::heatmap::FrameData)
