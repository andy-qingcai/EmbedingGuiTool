#pragma once

#include <QList>
#include <QMetaType>
#include <QString>

namespace egt::plot {

struct Sample {
    double x = 0;
    double y = 0;
};

/// Maps one parsed data x back to the producer's chunk timestamp. The plot
/// uses it to ask the source tool's text view to reveal the matching record.
struct TextAnchor {
    double x = 0;
    qint64 timestampNs = 0;
};

struct SeriesBatch {
    int series = 0;
    QList<Sample> samples;
    QString name;
    QString sourceId;
    /// This batch starts after a known gap (queue/text-buffer overflow or a
    /// source discontinuity). A consumer must break the line here.
    bool gap = false;
    /// Anchors for the parsed rows in this drain. Only the first batch of a
    /// drain carries them, so every x appears once.
    QList<TextAnchor> anchors;
};

} // namespace egt::plot

Q_DECLARE_METATYPE(egt::plot::Sample)
Q_DECLARE_METATYPE(egt::plot::SeriesBatch)
Q_DECLARE_METATYPE(QList<egt::plot::SeriesBatch>)
