#pragma once

#include "tools/ppk2/presentation/envelope.h"

#include <QColor>
#include <QWidget>

#include <optional>

namespace egt::ppk2::presentation {

/// Format a current given in uA with an adaptive unit (nA/uA/mA/A).
QString formatCurrentUa(double valueUa);
/// Format a relative time with a precision that fits its magnitude.
QString formatTimeS(double seconds);

/// Self-drawn current envelope chart (pure QPainter, no chart library).
///
/// The chart never walks every sample: EnvelopeBuffer already folded the stream
/// into min/max buckets, and buckets narrower than a pixel are merged into
/// columns before drawing. The X axis is time relative to the measurement start.
class PowerChart : public QWidget {
    Q_OBJECT
public:
    explicit PowerChart(QWidget *parent = nullptr);

    void setEnvelope(EnvelopeBuffer *envelope);
    /// Visible time span; nullopt shows the whole retained buffer.
    void setWindowSeconds(std::optional<double> seconds);
    void setLogScale(bool enabled);
    void refresh();
    void clear();

    bool hasData() const;
    bool logScale() const { return m_logScale; }
    std::optional<double> windowSeconds() const { return m_windowSeconds; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    EnvelopeBuffer *m_envelope = nullptr;
    std::optional<double> m_windowSeconds;
    bool m_logScale = false;
};

} // namespace egt::ppk2::presentation
