#pragma once

#include <QByteArray>
#include <QList>

namespace egt::plot {

/// Extract finite numeric columns from one text line. The first number is the
/// x value; the remaining numbers become series 0..N-1. Pure: no I/O, no Qt
/// Widgets.
QList<double> parseNumberColumns(const QByteArray &line);

} // namespace egt::plot
