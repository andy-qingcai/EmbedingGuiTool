#pragma once

#include "tools/tsprof/domain/models.h"

#include <QVector>

namespace egt::tsprof {

/// Linear-interpolation percentile over a sorted, non-empty sample set,
/// matching numpy's default method. `q` is in [0, 1].
double percentile(const QVector<quint64> &sortedValues, double q);

/// Population statistics of `values`; the input is copied and sorted.
/// An empty input yields a Stats with count == 0.
Stats describe(QVector<quint64> values);

} // namespace egt::tsprof
