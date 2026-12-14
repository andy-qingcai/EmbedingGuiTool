#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace egt::bus {

/// A logic capture cannot have more channels than the workbench can map.
inline constexpr int kMaxChannels = 16;
/// Parsed data rows a capture may hold.
inline constexpr int kMaxRows = 2000000;
/// Transitions (level changes) across every channel of one capture.
inline constexpr int kMaxTransitions = 4000000;

struct CaptureLimits {
    int maxChannels = kMaxChannels;
    int maxRows = kMaxRows;
    int maxTransitions = kMaxTransitions;
};

/// One level change of one channel, at `time` seconds after the capture start.
struct Transition {
    double time = 0.0;
    quint8 level = 0;
};

/// A digital capture: named channels and their sorted level transitions.
///
/// The model is a sampled snapshot log narrowed to its transitions: every
/// parsed CSV row is offered through appendRow(), which stores only the
/// channels whose level changed. Transitions therefore stay strictly sorted by
/// time per channel, and `levelAt` / `lowerBound` answer level and edge
/// queries without a second representation.
///
/// Bounds are explicit: a capture refuses channels beyond `maxChannels`, rows
/// beyond `maxRows` and transitions beyond `maxTransitions` with a sentence
/// instead of growing memory. The class is QtCore-only and owns no file or
/// worker thread.
class Capture {
public:
    Capture() = default;
    /// `channelNames` is assumed valid (non-empty, unique); CSV parsing uses
    /// setChannels() so malformed headers are reported.
    explicit Capture(QStringList channelNames, CaptureLimits limits = {});

    /// Replace the channel set and drop every row. Returns false + `error` for
    /// an empty, duplicated or over-limit header.
    bool setChannels(QStringList channelNames, QString *error, CaptureLimits limits = {});

    /// Append one sampled row. `levels` must hold one 0/1 value per channel.
    /// Equal consecutive levels create no transition; rows with the same time
    /// as the previous row update that time's level instead of appending a
    /// second transition. Returns false + `error` for a size mismatch, a
    /// non-monotonic time, an invalid level or a bound being exceeded.
    bool appendRow(double time, const QVector<quint8> &levels, QString *error);

    int channelCount() const { return int(m_names.size()); }
    QStringList channelNames() const { return m_names; }
    /// -1 when no channel has that name; exact match first, then
    /// case-insensitive.
    int channelIndex(const QString &name) const;

    bool hasRows() const { return m_hasRows; }
    int rowCount() const { return m_rows; }
    int transitionTotal() const { return m_transitionTotal; }
    double startTime() const { return m_startTime; }
    double endTime() const { return m_endTime; }

    int transitionCount(int channel) const;
    /// Invalid channel/index returns a zero Transition.
    Transition transitionAt(int channel, int index) const;
    /// A copy of the channel's transitions (tests and small exports only).
    QVector<Transition> transitions(int channel) const;
    /// Index of the first transition at or after `time` (transitionCount when
    /// there is none).
    int lowerBound(int channel, double time) const;

    /// Level in effect at `time` (the last transition whose time is <= `time`).
    /// Before the first transition the first level is returned; an empty
    /// channel returns 0.
    quint8 levelAt(int channel, double time) const;
    /// Level in effect just before `time`, ignoring transitions exactly at
    /// `time`. Used to classify SDA changes against the SCL level they see.
    quint8 levelBefore(int channel, double time) const;

private:
    bool validChannel(int channel) const;
    const QVector<Transition> *channelTransitions(int channel) const;

    QStringList m_names;
    QVector<QVector<Transition>> m_transitions;
    CaptureLimits m_limits;
    int m_rows = 0;
    int m_transitionTotal = 0;
    bool m_hasRows = false;
    double m_startTime = 0.0;
    double m_endTime = 0.0;
    double m_lastTime = 0.0;
};

/// Outcome of importing one capture file. Shared by the CSV and VCD parsers so
/// the application layer handles both formats through one type; `error` is a
/// Chinese sentence that includes the line number when the format has lines.
struct CaptureParseResult {
    bool ok = false;
    QString error;
    /// Empty when `ok` is false.
    Capture capture;
    QStringList warnings;
    bool cancelled = false;
};

} // namespace egt::bus
