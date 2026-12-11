#pragma once

#include "core/SeriesBuffer.h"

#include <QColor>
#include <QPointF>
#include <QStringList>
#include <QWidget>
#include <vector>

class QTimer;

/// A QPainter chart built for large series: it never walks a million points at
/// paint time; SeriesBuffer folds the visible window into one min/max bucket per
/// pixel. Wheel zooms, drag pans, double-click resets.
class PlotChart : public QWidget {
    Q_OBJECT
public:
    explicit PlotChart(QWidget *parent = nullptr);
    ~PlotChart() override;

    /// Hard upper bound shared with SeriesCatalog: one buffer per slot.
    static constexpr int kMaxSeries = 32;

    int seriesCount() const;
    void setSeriesCount(int count);
    SeriesBuffer *series(int index);
    void setSeriesName(int index, const QString &name);
    QString seriesName(int index) const;
    /// Palette index, not a QColor, so callers can persist metadata without QtGui.
    void setSeriesColorIndex(int index, int colorIndex);
    int seriesColorIndex(int index) const;
    static QColor paletteColor(int colorIndex);
    void setSeriesVisible(int index, bool visible);
    bool seriesVisible(int index) const;
    void clear();

    QRectF xRange() const;
    void resetView();
    void followLatest();
    void setXRange(double min, double max);
    void setFollowLatest(bool follow);
    bool isFollowingLatest() const { return m_follow; }
    void setRefreshIntervalMs(int intervalMs);
    int refreshIntervalMs() const;
    /// Number of times a visible series had to fold its data. Stays flat
    /// across idle repaints of an unchanged view.
    quint64 bucketRebuildCount() const;

signals:
    void painted(qint64 elapsedMs, int bucketsDrawn);
    /// Nearest visible curve under the pointer. `series` is -1 when the
    /// pointer left the plot or no curve is close enough. Consumers use it to
    /// reveal the producer's text record for that x.
    void hovered(int series, double x, double y, bool inside);

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    QRect plotRect() const;
    void drawHover(QPainter &painter, const QRect &plot, bool dark);
    void emitHoverSignal();

    struct BucketCache {
        quint64 revision = ~quint64(0);
        double xMin = 0;
        double xMax = 0;
        int pixels = 0;
        std::vector<PlotBucket> buckets;
    };

    std::vector<SeriesBuffer *> m_series;
    std::vector<BucketCache> m_bucketCache;
    std::vector<int> m_colorIndexes;
    std::vector<bool> m_visible;
    QStringList m_names;
    quint64 m_bucketRebuilds = 0;
    QPointF m_mousePos;
    bool m_mouseInside = false;
    QTimer *m_refreshTimer = nullptr;
    double m_xMin = 0;
    double m_xMax = 10;
    double m_yMin = -1.5;
    double m_yMax = 1.5;
    bool m_dragging = false;
    bool m_follow = true;
    QPointF m_dragStart;
    double m_dragXMin = 0;
    double m_dragXMax = 10;
};
