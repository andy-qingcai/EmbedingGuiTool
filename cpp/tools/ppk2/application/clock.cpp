#include "tools/ppk2/application/clock.h"

#include <QDateTime>
#include <QMutexLocker>

#include <chrono>
#include <stdexcept>

namespace egt::ppk2::application {

qint64 SystemClock::nowNs() const
{
    return QDateTime::currentMSecsSinceEpoch() * 1'000'000LL;
}

qint64 SystemClock::monotonicNs() const
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

qint64 ManualClock::nowNs() const
{
    QMutexLocker lock(&m_mutex);
    return m_wallNs;
}

qint64 ManualClock::monotonicNs() const
{
    QMutexLocker lock(&m_mutex);
    return m_monoNs;
}

void ManualClock::advance(qint64 deltaNs)
{
    if (deltaNs < 0) {
        throw std::invalid_argument("delta_ns must be >= 0");
    }
    QMutexLocker lock(&m_mutex);
    m_wallNs += deltaNs;
    m_monoNs += deltaNs;
}

void ManualClock::setWall(qint64 wallNs)
{
    QMutexLocker lock(&m_mutex);
    m_wallNs = wallNs;
}

} // namespace egt::ppk2::application
