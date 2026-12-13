#pragma once

namespace egt::imu::domain {

/// Display-only complementary attitude estimate.
///
/// The device points along +X and its top normal is +Z. With +X forward, roll
/// is rotation about X, pitch about Y and yaw about Z. Roll/pitch are anchored
/// by gravity through a slow blend, so they do not drift; yaw has no absolute
/// reference (there is no magnetometer) and is a pure gyro integration.
///
/// This is NOT the air-mouse pointer algorithm from docs/04: no Mahony/Madgwick
/// estimator, bias handling, deadband, freezing or cursor mapping. It exists so
/// the monitor can show a plausible attitude while streaming.
class ComplementaryAttitude {
public:
    void reset();

    /// `gyroDps` in degrees/second, `accelG` in g, `dtS` in seconds.
    void update(const double gyroDps[3], const double accelG[3], double dtS);

    bool initialized() const { return m_initialized; }
    double rollDeg() const { return m_roll; }
    double pitchDeg() const { return m_pitch; }
    double yawDeg() const { return m_yaw; }

    /// Blend weight of the gyro prediction per step.
    static constexpr double kGyroWeight = 0.98;

private:
    double m_roll = 0.0;
    double m_pitch = 0.0;
    double m_yaw = 0.0;
    bool m_initialized = false;
};

} // namespace egt::imu::domain
