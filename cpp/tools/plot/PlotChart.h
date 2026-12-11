#pragma once

#include <QColor>
#include <QPointF>
#include <QStringList>
#include <QWidget>
#include <vector>

class SeriesBuffer;
class QTimer;

/// A QPainter chart built for large series: it never walks a million points at
/// paint time; SeriesBuffer folds the visible window into one min/max bucket per
/// pixel. Wheel zooms, drag pans, double-click resets.
class PlotChart : public QWidget {
    Q_OBJECT
public:
    explicit PlotChart(QWidget *parent = nullptr);
    ~PlotChart() override;

    int seriesCount() const;
    void setSeriesCount(int count);
    SeriesBuffer *series(int index);
    void setSeriesName(int index, const QString &name);
    QString seriesName(int index) const;
    void clear();

    QRectF xRange() const;
    void resetView();
    void followLatest();
    void setXRange(double min, double max);
    void setFollowLatest(bool follow);
    void setRefreshIntervalMs(int intervalMs);
    int refreshIntervalMs() const;

signals:
    void painted(qint64 elapsedMs, int bucketsDrawn);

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

    std::vector<SeriesBuffer *> m_series;
    std::vector<QColor> m_colors;
    QStringList m_names;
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
