#include "tools/ppk2/infrastructure/fake_gateway.h"

#include "tools/ppk2/domain/model.h"

#include <QMutexLocker>

#include <algorithm>
#include <chrono>

namespace egt::ppk2::infrastructure {

namespace {

constexpr double kClockedBreatherS = 0.001;

} // namespace

const application::DeviceIdentity &fakeDefaultIdentity()
{
    static const application::DeviceIdentity identity = [] {
        application::DeviceIdentity value;
        value.hwCode = 45299;
        value.ia = 60.0;
        value.calibrated = false;
        value.vddMv = 5000;
        value.firmwareMode = 2;
        value.raw = QStringLiteral("Calibrated: 0\nVDD: 5000\nHW: 45299\nmode: 2\nIA: 60\nEND\n");
        return value;
    }();
    return identity;
}

QByteArray sampleWordBytes(int adc14, int range, int counter, int logic)
{
    const quint32 word = (static_cast<quint32>(adc14) & 0x3FFFu)
        | ((static_cast<quint32>(range) & 0x7u) << 14)
        | ((static_cast<quint32>(counter) & 0x3Fu) << 18)
        | ((static_cast<quint32>(logic) & 0xFFu) << 24);
    QByteArray out(4, '\0');
    out[0] = static_cast<char>(word & 0xFFu);
    out[1] = static_cast<char>((word >> 8) & 0xFFu);
    out[2] = static_cast<char>((word >> 16) & 0xFFu);
    out[3] = static_cast<char>((word >> 24) & 0xFFu);
    return out;
}

QByteArray encodeStream(const QVector<int> &adc14Values, int startCounter,
                        const QVector<int> &ranges, const QVector<int> &logicValues,
                        const QVector<int> &counters)
{
    QByteArray out;
    out.reserve(adc14Values.size() * 4);
    for (int index = 0; index < adc14Values.size(); ++index) {
        const int counter = counters.size() > index
            ? counters.at(index)
            : (startCounter + index) % domain::kCounterMod;
        const int range = ranges.size() > index ? ranges.at(index) : 0;
        const int logic = logicValues.size() > index ? logicValues.at(index) : 0;
        out.append(sampleWordBytes(adc14Values.at(index), range, counter, logic));
    }
    return out;
}

FakeProbeGateway::FakeProbeGateway(application::ManualClock *clock,
                                   std::optional<application::DeviceIdentity> identity,
                                   std::optional<domain::CalibrationTable> calibration)
    : m_clock(clock)
    , m_identity(identity.has_value() ? identity : std::optional<application::DeviceIdentity>(
                                             fakeDefaultIdentity()))
    , m_calibration(calibration.value_or(domain::CalibrationTable()))
{
}

FakeProbeGateway::~FakeProbeGateway() = default;

QList<QString> FakeProbeGateway::commandNames() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<QString> names;
    for (const Recorded &command : m_commands) {
        names.append(command.name);
    }
    return names;
}

QList<QVariant> FakeProbeGateway::commandsOf(const QString &name) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<QVariant> values;
    for (const Recorded &command : m_commands) {
        if (command.name == name) {
            values.append(command.value);
        }
    }
    return values;
}

QList<std::thread::id> FakeProbeGateway::commandThreads(const QString &name) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<std::thread::id> ids;
    for (const Recorded &command : m_commands) {
        if (command.name == name) {
            ids.append(command.thread);
        }
    }
    return ids;
}

int FakeProbeGateway::commandCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_commands.size());
}

QList<QString> FakeProbeGateway::discover()
{
    record(QStringLiteral("discover"));
    if (discoverError.has_value()) {
        const application::GatewayError error = *discoverError;
        throw error;
    }
    return discoverPorts;
}

void FakeProbeGateway::open(const QString &port)
{
    record(QStringLiteral("open"), port);
    ++openCalls;
    if (openGate) {
        openGate->wait();
    }
    if (openError.has_value()) {
        const application::GatewayError error = *openError;
        throw error;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_connected = true;
}

void FakeProbeGateway::close()
{
    record(QStringLiteral("close"));
    std::lock_guard<std::mutex> lock(m_mutex);
    ++closeCalls;
    m_connected = false;
    m_streaming = false;
}

bool FakeProbeGateway::isConnected() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_connected;
}

std::optional<application::DeviceIdentity> FakeProbeGateway::identity() const
{
    return m_identity;
}

domain::CalibrationTable FakeProbeGateway::calibration() const
{
    return m_calibration;
}

void FakeProbeGateway::setMode(domain::MeasurementMode mode)
{
    guarded(QStringLiteral("set_mode"), static_cast<int>(mode));
}

void FakeProbeGateway::setSourceVoltage(domain::SourceVoltage voltage)
{
    guarded(QStringLiteral("set_source_voltage"), voltage.millivolts);
}

void FakeProbeGateway::setDutPower(bool on)
{
    guarded(QStringLiteral("set_dut_power"), on);
}

void FakeProbeGateway::setResistorRange(std::optional<int> range)
{
    guarded(QStringLiteral("set_resistor_range"), range.has_value() ? QVariant(*range)
                                                                   : QVariant());
}

void FakeProbeGateway::setSpikeFiltering(bool on)
{
    guarded(QStringLiteral("set_spike_filtering"), on);
}

void FakeProbeGateway::startStream()
{
    record(QStringLiteral("start_stream"));
    if (auto it = commandErrors.find(QStringLiteral("start_stream"));
        it != commandErrors.end()) {
        const application::GatewayError error = it->second;
        commandErrors.erase(it);
        throw error;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_streaming = true;
    ++startStreamCalls;
}

void FakeProbeGateway::stopStream()
{
    record(QStringLiteral("stop_stream"));
    if (auto it = commandErrors.find(QStringLiteral("stop_stream"));
        it != commandErrors.end()) {
        const application::GatewayError error = it->second;
        commandErrors.erase(it);
        throw error;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_streaming = false;
    ++stopStreamCalls;
}

QByteArray FakeProbeGateway::readStream(int maxBytes, double timeout)
{
    QByteArray chunk;
    bool breathe = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++readCalls;
        if (!m_connected) {
            throw application::GatewayError(application::GatewayErrorKind::DeviceLost,
                                            QStringLiteral("fake gateway is closed"));
        }
        if (readError.has_value() && readErrorAfter <= 0) {
            const application::GatewayError error = *readError;
            readError.reset();
            throw error;
        }
        if (readError.has_value()) {
            --readErrorAfter;
        }
        if (!m_rx.isEmpty()) {
            QByteArray head = m_rx.first();
            if (head.size() <= maxBytes) {
                m_rx.removeFirst();
            } else {
                m_rx[0] = head.mid(maxBytes);
                head = head.left(maxBytes);
            }
            chunk = head;
            // Delivering N samples takes N sample periods of device time.
            if (m_clock) {
                m_clock->advance((chunk.size() / 4)
                                 * static_cast<qint64>(domain::kSamplePeriodS * 1e9));
            }
            breathe = true;
        } else {
            ++readTimeouts;
            if (m_clock) {
                m_clock->advance(static_cast<qint64>(timeout * 1e9));
            }
            breathe = true;
        }
    }
    if (breathe) {
        std::this_thread::sleep_for(std::chrono::microseconds(
            static_cast<int>(kClockedBreatherS * 1e6)));
    }
    return chunk;
}

void FakeProbeGateway::scriptStream(const QByteArray &data)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rx.append(data);
}

void FakeProbeGateway::failReadsAfter(int successfulReads, application::GatewayError error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    readError = std::move(error);
    readErrorAfter = std::max(successfulReads, 0);
}

void FakeProbeGateway::failCommand(const QString &name, application::GatewayError error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    commandErrors.insert_or_assign(name, std::move(error));
}

void FakeProbeGateway::record(const QString &name, const QVariant &value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_commands.append(Recorded{name, value, std::this_thread::get_id()});
}

void FakeProbeGateway::guarded(const QString &name, const QVariant &value)
{
    record(name, value);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (auto it = commandErrors.find(name); it != commandErrors.end()) {
        const application::GatewayError error = it->second;
        commandErrors.erase(it);
        throw error;
    }
}

} // namespace egt::ppk2::infrastructure
