#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

namespace egt::plot {

enum class ParseKind { Auto, KeyValue, Delimited, Regex, Printf };

/// How a text line becomes named numbers. `Auto` accepts key=value pairs when
/// present, otherwise numeric columns; `Delimited` splits explicit columns;
/// `Regex` uses named capture groups; `Printf` converts printf-style formats
/// into one or more message rules (one per line).
struct ParserSpec {
    ParseKind kind = ParseKind::Auto;
    QString delimiter; // empty = comma/whitespace detection
    QString pattern;   // regex with named groups

    bool validate(QString *error) const;
    QString describe() const;
};

struct ParsedRow {
    double x = 0;
    bool hasExplicitX = false;
    QList<QPair<QString, double>> values;
};

/// Parse one line. Returns an empty row for blank/unparsable input. `rowIndex`
/// is the fallback x when the line has no explicit x/t/time column.
ParsedRow parseRow(const QByteArray &line, const ParserSpec &spec, double rowIndex);

} // namespace egt::plot
