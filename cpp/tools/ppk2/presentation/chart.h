#pragma once

#include "tools/ppk2/presentation/envelope.h"

#include <QColor>
#include <QPointF>
#include <QWidget>

#include <optional>

class QTimer;

namespace egt::ppk2::presentation {

/// Format a current given in uA with an adaptive unit (nA/uA/mA/A).
QString formatCurrentUa(double valueUa);
/// Format a relative time with a precision that fits its magnitude.
QString formatTimeS(double seconds);

/// Self-drawn current envelope chart (pure QPainter, no chart library).
///
/// The chart never walks every sample: EnvelopeBuffer already folded the stream
/// into min/max buckets, and buckets narrower than a pixel are merged into
/// columns before drawing. It repaints at a fixed 60/30 Hz independent of the
/// sample rate, shows a hover crosshair, zooms on horizontal/vertical wheel
/// (left/up out, right/down in), pans by dragging and restores "follow latest"
/// on double click. Shift+drag selects a time range and emits its statistics.
class PowerChart : public QWidget {
    Q_OBJECT
public:
    explicit PowerChart(QWidget *parent = nullptr);

    void setEnvelope(EnvelopeBuffer *envelope);
    /// Visible time span; nullopt shows the whole retained buffer.
    void setWindowSeconds(std::optional<double> seconds);
    void setLogScale(bool enabled);
    void setRefreshIntervalMs(int intervalMs);
    int refreshIntervalMs() const;
    void refresh();
    void clear();

    bool hasData() const;
    bool logScale() const { return m_logScale; }
    std::optional<double> windowSeconds() const { return m_windowSeconds; }
    bool hasSelection() const { return m_hasSelection; }
    double selectionStartS() const { return m_selectionStartS; }
    double selectionEndS() const { return m_selectionEndS; }
    void clearSelection();

signals:
    void selectionChanged(const egt::ppk2::presentation::RangeStats &stats, double startS,
                          double endS);
    void selectionCleared();

protected:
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
    bool dataRange(qint64 *first, qint64 *end) const;
    bool visibleTimeRange(double *t0, double *t1) const;
    double timeAtX(double x) const;
    double xAtTime(double time) const;
    void followLatest();
    void setManualRange(double startS, double endS);
    void finishSelection();
    void drawHover(QPainter &painter, const QRect &plot, bool dark, double t0, double t1);
    void drawSelection(QPainter &painter, const QRect &plot, double t0, double t1);

    EnvelopeBuffer *m_envelope = nullptr;
    std::optional<double> m_windowSeconds;
    bool m_logScale = false;
    QTimer *m_refreshTimer = nullptr;

    bool m_manualView = false;
    double m_viewStartS = 0.0;
    double m_viewEndS = 5.0;
    bool m_followLatest = true;

    QPointF m_mousePos;
    bool m_mouseInside = false;
    bool m_panning = false;
    QPointF m_panStart;
    double m_panStartS = 0.0;
    double m_panEndS = 5.0;

    bool m_selecting = false;
    double m_selectStartX = 0.0;
    double m_selectEndX = 0.0;
    bool m_hasSelection = false;
    double m_selectionStartS = 0.0;
    double m_selectionEndS = 0.0;
    RangeStats m_selectionStats;
};

} // namespace egt::ppk2::presentation
