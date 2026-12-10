#include "tools/ppk2/infrastructure/mock_device.h"

#include "tools/ppk2/domain/converter.h"

#include <QThread>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace egt::ppk2::infrastructure {

QString mockDefaultMetadata()
{
    return QStringLiteral("Calibrated: 0\n"
                          "R0: 1031.64\n"
                          "R1: 101.65\n"
                          "R2: 10.15\n"
                          "R3: 0.94\n"
                          "R4: 0.043\n"
                          "GS0: 1\nGS1: 1\nGS2: 1\nGS3: 1\nGS4: 1\n"
                          "GI0: 1\nGI1: 1\nGI2: 1\nGI3: 1\nGI4: 1\n"
                          "O0: 0\nO1: 0\nO2: 0\nO3: 0\nO4: 0\n"
                          "VDD: 5000\n"
                          "HW: 45299\n"
                          "mode: 1\n"
                          "S0: 0\nS1: 0\nS2: 0\nS3: 0\nS4: 0\n"
                          "I0: 0\nI1: 0\nI2: 0\nI3: 0\nI4: 0\n"
                          "UG0: 1\nUG1: 1\nUG2: 1\nUG3: 1\nUG4: 1\n"
                          "IA: 60\n"
                          "END\n");
}

int adcFieldFor(double currentA, int range)
{
    const domain::CalibrationTable defaults;
    const int index = std::clamp(range, 0, domain::kRangeCount - 1);
    const double field = currentA * defaults.r[static_cast<size_t>(index)]
        / (4.0 * domain::kAdcMultiplier);
    return std::clamp(static_cast<int>(std::llround(field)), 0, 0x3FFF);
}

std::tuple<int, int, int> mockDefaultWaveform(int index, const MockDeviceState &state)
{
    const bool inPulse = 250 <= (index % 1000) && (index % 1000) < 350;
    const double currentA = inPulse ? 500e-6 : 9e-6;
    const int range = state.resistorRange.has_value()
        ? *state.resistorRange
        : (inPulse ? 1 : 0);
    const int adc = adcFieldFor(currentA, range) + (index % 7);
    const int logic = (index / 16) & 1; // logic input 0: square wave, 32-sample period
    return {adc, range, logic};
}

MockSerialPort::MockSerialPort(const QString &name, bool silent, WaveformFn waveform,
                               int gapEvery, const QByteArray &dirtyPrefix,
                               const QString &metadata, application::Clock *clock,
                               double timeout, int maxPendingBytes)
    : m_name(name)
    , m_metadata(metadata.isEmpty() ? mockDefaultMetadata() : metadata)
    , m_waveform(waveform ? std::move(waveform) : mockDefaultWaveform)
    , m_gapEvery(std::max(0, gapEvery))
    , m_silent(silent)
    , m_clock(clock)
    , m_maxPendingBytes(std::max(kWordSize, maxPendingBytes))
    , m_timeout(timeout)
    , m_rx(dirtyPrefix)
{
    if (!m_clock) {
        m_ownedClock = std::make_unique<application::SystemClock>();
        m_clock = m_ownedClock.get();
    }
}

int MockSerialPort::write(const QByteArray &data)
{
    if (isClosed()) {
        throw application::BytePortError(application::BytePortErrorKind::Io,
                                         QStringLiteral("串口 %1 已关闭").arg(m_name));
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_written.append(data);
    }
    if (m_silent || data.isEmpty()) {
        return data.size();
    }
    const auto cmd = static_cast<quint8>(data.at(0));
    std::lock_guard<std::mutex> lock(m_mutex);
    switch (cmd) {
    case 0x19: // GET_METADATA -> ASCII reply ending with END
        m_rx.append(m_metadata.toLatin1());
        break;
    case 0x06: // AVERAGE_START
        startStreamLocked();
        break;
    case 0x07: // AVERAGE_STOP
        m_state.streaming = false;
        break;
    case 0x11: // SET_POWER_MODE
        if (data.size() > 1) {
            const int mode = static_cast<quint8>(data.at(1));
            if (mode == 1 || mode == 2) {
                m_state.mode = static_cast<domain::MeasurementMode>(mode);
            }
        }
        break;
    case 0x0D: // REGULATOR_SET
        if (data.size() >= 3) {
            const int diff = (static_cast<quint8>(data.at(1)) - 3) * 256
                + static_cast<quint8>(data.at(2));
            m_state.vddMv = std::clamp(diff + domain::kVddMinMv - 32, domain::kVddMinMv,
                                       domain::kVddMaxMv);
        }
        break;
    case 0x0C: // DEVICE_RUNNING_SET
        if (data.size() > 1) {
            m_state.dutPower = static_cast<quint8>(data.at(1)) != 0;
        }
        break;
    case 0x12: // RES_USER_SET
        if (data.size() > 1) {
            m_state.resistorRange = static_cast<quint8>(data.at(1));
        }
        break;
    case 0x15:
        m_state.spikeFiltering = true;
        break;
    case 0x16:
        m_state.spikeFiltering = false;
        break;
    default:
        // 0x20 RESET and unknown opcodes are deliberately ignored: the tool's
        // normal flow never sends them (USB re-enumeration risk).
        break;
    }
    return data.size();
}

QByteArray MockSerialPort::read(int size)
{
    const int want = std::max(1, size);
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(static_cast<int>(m_timeout * 1000.0));
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_state.streaming) {
                generateDueLocked();
            }
            if (m_rx.size() >= want || m_closed) {
                return takeLocked(want);
            }
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            std::lock_guard<std::mutex> lock(m_mutex);
            return takeLocked(want);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

int MockSerialPort::inWaiting() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state.streaming) {
        generateDueLocked();
    }
    return m_rx.size();
}

void MockSerialPort::resetInputBuffer()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rx.clear();
    if (m_state.streaming) {
        // The device kept sampling while the buffer was discarded:
        // fast-forward so old samples are never "re-sent".
        m_generated = static_cast<int>(dueLocked());
    }
}

void MockSerialPort::close()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state.streaming = false;
    m_closed = true;
}

void MockSerialPort::setTimeout(double seconds)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_timeout = std::max(0.0, seconds);
}

void MockSerialPort::reopen()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state.streaming = false;
    m_closed = false;
    m_rx.clear();
}

MockDeviceState MockSerialPort::state() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state;
}

QVector<QByteArray> MockSerialPort::written() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_written;
}

bool MockSerialPort::isClosed() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_closed;
}

qint64 MockSerialPort::dueLocked() const
{
    const qint64 elapsedNs = m_clock->monotonicNs() - m_startMonoNs;
    if (elapsedNs <= 0) {
        return 0;
    }
    return elapsedNs * kMockRateHz / 1'000'000'000LL;
}

void MockSerialPort::startStreamLocked()
{
    m_state.streaming = true;
    m_startMonoNs = m_clock->monotonicNs();
    m_generated = 0;
    m_counter = 0;
}

void MockSerialPort::generateDueLocked() const
{
    const qint64 due = dueLocked();
    const int budget = m_maxPendingBytes - m_rx.size();
    const qint64 target = std::min<qint64>(due, static_cast<qint64>(m_generated + budget / kWordSize));
    while (m_generated < target) {
        auto [adc, range, logic] = m_waveform(m_generated, m_state);
        if (m_gapEvery > 0 && (m_generated + 1) % m_gapEvery == 0) {
            // Lost-sample injection: the counter skips one extra step, so
            // consumers see a mod-64 jump (the official missing-sample mark).
            m_counter = (m_counter + 1) & 0x3F;
        }
        const quint32 word = (static_cast<quint32>(adc) & 0x3FFFu)
            | ((static_cast<quint32>(range) & 0x7u) << 14)
            | ((static_cast<quint32>(m_counter) & 0x3Fu) << 18)
            | ((static_cast<quint32>(logic) & 0xFFu) << 24);
        char bytes[4];
        bytes[0] = static_cast<char>(word & 0xFFu);
        bytes[1] = static_cast<char>((word >> 8) & 0xFFu);
        bytes[2] = static_cast<char>((word >> 16) & 0xFFu);
        bytes[3] = static_cast<char>((word >> 24) & 0xFFu);
        m_rx.append(bytes, 4);
        m_counter = (m_counter + 1) & 0x3F;
        ++m_generated;
    }
}

QByteArray MockSerialPort::takeLocked(int size)
{
    const int count = std::min<int>(size, static_cast<int>(m_rx.size()));
    const QByteArray out = m_rx.left(count);
    m_rx.remove(0, count);
    return out;
}

// -- factory -------------------------------------------------------------------

MockPortFactory::MockPortFactory(PortMap ports)
    : m_ports(std::move(ports))
{
}

std::shared_ptr<application::SerialBytePort> MockPortFactory::open(const QString &port,
                                                                   double timeout)
{
    const auto it = m_ports.find(port);
    if (it == m_ports.end()) {
        throw application::BytePortError(application::BytePortErrorKind::OpenFailed,
                                         QStringLiteral("不存在的串口：%1").arg(port));
    }
    it.value()->reopen(); // constructing a serial port = opening it
    it.value()->setTimeout(timeout);
    return it.value();
}

QStringList MockPortFactory::candidatePorts() const
{
    return m_ports.keys();
}

MockPortFactory::PortMap MockPortFactory::ports() const
{
    return m_ports;
}

std::shared_ptr<MockPortFactory> MockPortFactory::defaultPair(application::Clock *clock)
{
    PortMap ports;
    ports.insert(QString::fromLatin1(kMockPortA),
                 std::make_shared<MockSerialPort>(QString::fromLatin1(kMockPortA), false,
                                                  WaveformFn{}, 0, QByteArray{}, QString{},
                                                  clock));
    ports.insert(QString::fromLatin1(kMockPortB),
                 std::make_shared<MockSerialPort>(QString::fromLatin1(kMockPortB), true,
                                                  WaveformFn{}, 0, QByteArray{}, QString{},
                                                  clock));
    return std::make_shared<MockPortFactory>(ports);
}

} // namespace egt::ppk2::infrastructure
