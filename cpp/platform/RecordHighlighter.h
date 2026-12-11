#pragma once

#include <QString>
#include <QtGlobal>

namespace egt {

/// Cross-tool navigation from a plot hover to the producer's text view.
///
/// A chart knows a data x, not a text line: it maps x to the timestamp of the
/// source chunk that produced the sample and asks the owner of that session to
/// reveal the corresponding record. Implementations live in the producing
/// tool's presentation layer and are registered in the ServiceRegistry; the
/// consumer only sees this interface, never the serial widget.
class IRecordHighlighter {
public:
    virtual ~IRecordHighlighter() = default;

    /// Scroll the session's text view to the record nearest `timestampNs`,
    /// select it and highlight it. False when the session is unknown, the
    /// record has been evicted, or no text view is showing it.
    virtual bool highlightAt(const QString &sessionId, qint64 timestampNs) = 0;

    /// Remove the temporary highlight for one session (mouse left the chart).
    virtual void clearHighlight(const QString &sessionId) = 0;
};

} // namespace egt
