#pragma once

#include "tools/imu/domain/Messages.h"

#include <QList>
#include <QWidget>

namespace egt::imu::presentation {

/// QPainter time-series for the three axes of one quantity.
///
/// Deliberately not QChart: the tool has no QtCharts dependency, the drawing is
/// a handful of polylines and the input is already bounded by the worker window.
/// A very dense window is strided down to widget width so paint cost stays tied
/// to the visible pixels, not to the sample count.
class ImuChart final : public QWidget {
public:
    enum class Kind { Gyro, Accel };

    explicit ImuChart(Kind kind, QWidget *parent = nullptr);

    void setSamples(const QList<egt::imu::domain::ImuSample> &samples);
    void setKind(Kind kind);
    Kind kind() const { return m_kind; }
    int sampleCount() const { return static_cast<int>(m_samples.size()); }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    double valueAt(const egt::imu::domain::ImuSample &sample, int axis) const;
    QString unit() const;
    QString title() const;

    Kind m_kind;
    QList<egt::imu::domain::ImuSample> m_samples;
    int m_maxSamples = 600;
};

} // namespace egt::imu::presentation
