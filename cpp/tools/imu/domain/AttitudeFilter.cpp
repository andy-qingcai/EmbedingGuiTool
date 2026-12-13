#include "tools/imu/domain/AttitudeFilter.h"

#include <algorithm>
#include <cmath>

namespace egt::imu::domain {
namespace {

constexpr double kRadToDeg = 57.29577951308232;

double wrapDegrees(double degrees)
{
    while (degrees > 180.0) {
        degrees -= 360.0;
    }
    while (degrees < -180.0) {
        degrees += 360.0;
    }
    return degrees;
}

} // namespace

void ComplementaryAttitude::reset()
{
    m_roll = 0.0;
    m_pitch = 0.0;
    m_yaw = 0.0;
    m_initialized = false;
}

void ComplementaryAttitude::update(const double gyroDps[3], const double accelG[3], double dtS)
{
    const double ax = accelG[0];
    const double ay = accelG[1];
    const double az = accelG[2];
    const double norm = std::sqrt(ax * ax + ay * ay + az * az);
    if (norm < 1e-6) {
        return; // accelerometer reading unusable; leave the estimate alone
    }

    const double rollAcc = std::atan2(ay, az) * kRadToDeg;
    const double pitchAcc = std::atan2(-ax, std::sqrt(ay * ay + az * az)) * kRadToDeg;

    if (!m_initialized) {
        m_roll = rollAcc;
        m_pitch = pitchAcc;
        m_yaw = 0.0;
        m_initialized = true;
        return;
    }

    const double dt = std::clamp(dtS, 0.0, 0.1);
    m_roll = kGyroWeight * (m_roll + gyroDps[0] * dt) + (1.0 - kGyroWeight) * rollAcc;
    m_pitch = kGyroWeight * (m_pitch + gyroDps[1] * dt) + (1.0 - kGyroWeight) * pitchAcc;
    m_pitch = std::clamp(m_pitch, -90.0, 90.0);
    m_yaw = wrapDegrees(m_yaw + gyroDps[2] * dt);
}

} // namespace egt::imu::domain
