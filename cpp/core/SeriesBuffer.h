#pragma once

#include <QMutex>
#include <vector>

struct PlotPoint {
    double x = 0;
    double y = 0;
};

struct PlotBucket {
    double min = 0;
    double max = 0;
    bool has = false;
};

/// A fixed-capacity ring of points. The GUI asks for per-pixel min/max buckets
/// under one lock; it never copies a million points just to paint a screen.
class SeriesBuffer {
public:
    explicit SeriesBuffer(qsizetype capacity = 2 * 1024 * 1024);

    void append(double x, double y);
    void append(const PlotPoint *points, qsizetype count);
    void clear();

    qsizetype size() const;
    qsizetype capacity() const;
    quint64 droppedPoints() const;
    bool latest(PlotPoint *out) const;
    double firstX() const;
    double lastX() const;

    /// Fold the points in [xMin, xMax] into `pixels` buckets, preserving the
    /// min and max of every bucket (the envelope, not a sampled polyline).
    std::vector<PlotBucket> minMaxBuckets(double xMin, double xMax, int pixels) const;

private:
    mutable QMutex m_mutex;
    std::vector<PlotPoint> m_points;
    qsizetype m_head = 0;
    qsizetype m_size = 0;
    quint64 m_dropped = 0;
};
