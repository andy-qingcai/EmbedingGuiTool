#pragma once

#include "tools/ppk2/application/clock.h"
#include "tools/ppk2/application/ports.h"
#include "tools/ppk2/domain/model.h"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <utility>

namespace egt::ppk2::infrastructure {

/// Integral copy of the official 100 kSa/s sample rate for exact integer math.
inline constexpr int kMockRateHz = 100000;
/// One stream sample word occupies 4 bytes.
inline constexpr int kWordSize = 4;
/// Default receive-buffer cap (bytes of unread stream data): ~4 s of stream.
inline constexpr int kMaxPendingBytes = 4 * 1024 * 1024;

inline constexpr char kMockPortA[] = "MOCK-PPK2-A"; ///< answers 0x19
inline constexpr char kMockPortB[] = "MOCK-PPK2-B"; ///< silent: the second usbmodem port

/// Real-device sample style metadata, uncalibrated.
QString mockDefaultMetadata();

/// Command state of the simulated device (what the mock "remembers").
struct MockDeviceState {
    domain::MeasurementMode mode = domain::MeasurementMode::Ampere;
    int vddMv = 5000;
    bool dutPower = false;
    std::optional<int> resistorRange;
    bool spikeFiltering = true;
    bool streaming = false;
};

/// (adcField, range, logic) for sample `index`; adcField is the raw 14-bit value.
using WaveformFn = std::function<std::tuple<int, int, int>(int, const MockDeviceState &)>;

/// Raw 14-bit ADC field that converts (default calibration) to `currentA`.
int adcFieldFor(double currentA, int range);

/// Synthetic load: 9 uA baseline with a 500 uA pulse burst every 1000 samples.
std::tuple<int, int, int> mockDefaultWaveform(int index, const MockDeviceState &state);

/// In-memory SerialBytePort implementing one simulated PPK2 port.
///
/// No background thread: read()/inWaiting() lazily generate the samples that
/// are due at "elapsed time since 0x06 x 100 kSa/s". With a ManualClock tests
/// advance time deterministically; with the system clock the stream flows in
/// real time. The receive buffer is bounded by maxPendingBytes.
class MockSerialPort : public application::SerialBytePort {
public:
    explicit MockSerialPort(const QString &name, bool silent = false,
                            WaveformFn waveform = {}, int gapEvery = 0,
                            const QByteArray &dirtyPrefix = {}, const QString &metadata = {},
                            application::Clock *clock = nullptr, double timeout = 0.2,
                            int maxPendingBytes = kMaxPendingBytes);

    int write(const QByteArray &data) override;
    QByteArray read(int size) override;
    int inWaiting() const override;
    void resetInputBuffer() override;
    void close() override;
    void setTimeout(double seconds) override;

    void reopen();
    QString name() const { return m_name; }
    MockDeviceState state() const;
    QVector<QByteArray> written() const;
    bool isClosed() const;

private:
    qint64 dueLocked() const;
    void startStreamLocked();
    void generateDueLocked() const;
    QByteArray takeLocked(int size);

    QString m_name;
    QString m_metadata;
    WaveformFn m_waveform;
    int m_gapEvery = 0;
    bool m_silent = false;
    application::Clock *m_clock = nullptr;
    std::unique_ptr<application::Clock> m_ownedClock;
    int m_maxPendingBytes = kMaxPendingBytes;
    double m_timeout = 0.2;

    mutable std::mutex m_mutex;
    MockDeviceState m_state;
    mutable QByteArray m_rx;
    QVector<QByteArray> m_written;
    qint64 m_startMonoNs = 0;
    mutable int m_generated = 0;
    mutable int m_counter = 0;
    bool m_closed = false;
};

/// SerialPortFactory over a fixed name -> mock-port mapping.
class MockPortFactory {
public:
    using PortMap = QMap<QString, std::shared_ptr<MockSerialPort>>;

    explicit MockPortFactory(PortMap ports = {});
    std::shared_ptr<application::SerialBytePort> open(const QString &port, double timeout);
    QStringList candidatePorts() const;
    PortMap ports() const;

    /// The standard mock setup: port A answers, port B is silent.
    static std::shared_ptr<MockPortFactory> defaultPair(application::Clock *clock = nullptr);

private:
    PortMap m_ports;
};

} // namespace egt::ppk2::infrastructure
