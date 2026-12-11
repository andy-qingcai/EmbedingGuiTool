#pragma once

#include <QMutex>
#include <deque>
#include <vector>

struct PlotPoint {
    double x = 0;
    double y = 0;
};

struct PlotBucket {
    double min = 0;
    double max = 0;
    bool has = false;
    /// A known data gap starts in this bucket; the centre line must not
    /// connect the previous sample to the next one across it.
    bool gapBefore = false;
};

/// A value readout for the hover crosshair. Recent raw points return the
/// nearest sample; points that only survive in summarized history return the
/// block's min/max and centre instead of pretending to be exact.
struct SeriesValueAtX {
    bool has = false;
    bool summarized = false;
    double x = 0;
    double y = 0;
    double min = 0;
    double max = 0;
};

/// A fixed raw ring plus a bounded multi-resolution history. When the raw ring
/// wraps, the oldest points are not lost: they are folded into min/max blocks.
/// Past the block cap adjacent blocks merge, so the full x range stays visible
/// at coarser resolution while recent data keeps full detail.
class SeriesBuffer {
public:
    explicit SeriesBuffer(qsizetype capacity = 2 * 1024 * 1024);

    void append(double x, double y);
    void append(const PlotPoint *points, qsizetype count);
    /// Record a gap after the newest sample (or at x, for tests). The chart
    /// breaks the centre line there instead of drawing through lost data.
    void appendGap();
    void appendGap(double x);
    qsizetype gapCount() const;
    void clear();
    /// Display transform y' = y * gain + offset; raw samples stay untouched.
    void setTransform(double gain, double offset);
    double gain() const;
    double offset() const;

    qsizetype size() const;
    qsizetype capacity() const;
    quint64 summarizedPoints() const;
    /// Monotonic change counter for stored/display data. Appending points,
    /// clearing and an accepted setTransform bump it; calls that leave the
    /// data untouched (empty append, non-finite transform) do not. A render
    /// cache can key on (revision, xMin, xMax, pixels).
    quint64 revision() const;
    bool latest(PlotPoint *out) const;
    double firstX() const;
    double lastX() const;
    SeriesValueAtX valueAt(double x) const;

    /// Fold the raw points and summarized history in [xMin, xMax] into `pixels`
    /// buckets, preserving the min and max of every bucket (an envelope).
    std::vector<PlotBucket> minMaxBuckets(double xMin, double xMax, int pixels) const;

private:
    struct HistoryBlock {
        double x0 = 0;
        double x1 = 0;
        double min = 0;
        double max = 0;
        qsizetype points = 0;
    };

    void foldPoint(const PlotPoint &point);
    void mergeHistoryLocked();

    mutable QMutex m_mutex;
    std::vector<PlotPoint> m_points;
    qsizetype m_head = 0;
    qsizetype m_size = 0;
    std::deque<HistoryBlock> m_history;
    /// Gap positions in x order. Bounded: when the cap is reached the oldest
    /// gap is forgotten (a line may then bridge that old gap again).
    std::deque<double> m_gaps;
    quint64 m_summarized = 0;
    quint64 m_revision = 0;
    double m_gain = 1.0;
    double m_offset = 0.0;
};
