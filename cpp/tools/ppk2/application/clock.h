#pragma once

#include <QMutex>

#include <cstdint>

namespace egt::ppk2::application {

/// Read-only time source; anything time-dependent takes one so tests can drive it.
class Clock {
public:
    virtual ~Clock() = default;

    /// Wall-clock time in nanoseconds since the epoch.
    virtual qint64 nowNs() const = 0;
    /// Monotonic time in nanoseconds; only differences are meaningful.
    virtual qint64 monotonicNs() const = 0;
};

class SystemClock : public Clock {
public:
    qint64 nowNs() const override;
    qint64 monotonicNs() const override;
};

/// Deterministic clock for tests: time only moves when advance() is called.
class ManualClock : public Clock {
public:
    explicit ManualClock(qint64 wallNs = 1'700'000'000'000'000'000LL, qint64 monoNs = 0)
        : m_wallNs(wallNs)
        , m_monoNs(monoNs)
    {
    }

    qint64 nowNs() const override;
    qint64 monotonicNs() const override;
    void advance(qint64 deltaNs);
    void setWall(qint64 wallNs);

private:
    mutable QMutex m_mutex;
    qint64 m_wallNs = 0;
    qint64 m_monoNs = 0;
};

} // namespace egt::ppk2::application
