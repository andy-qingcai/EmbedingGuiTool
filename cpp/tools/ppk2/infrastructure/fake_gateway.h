#pragma once

#include "tools/ppk2/application/clock.h"
#include "tools/ppk2/application/ports.h"

#include <QByteArray>
#include <QList>
#include <map>
#include <QString>
#include <QVariant>
#include <QVector>

#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace egt::ppk2::infrastructure {

/// A one-way latch tests use to park a fake device inside a call.
class Gate {
public:
    void wait()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait(lock, [this] { return m_open; });
    }
    void set()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_open = true;
        }
        m_cv.notify_all();
    }
    void reset()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_open = false;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_open = false;
};

/// Device identity every fake reports unless told otherwise.
const application::DeviceIdentity &fakeDefaultIdentity();

/// One 4-byte little-endian sample word in the device's wire format.
QByteArray sampleWordBytes(int adc14, int range, int counter, int logic = 0);

/// Encode consecutive sample words; `counters` overrides auto-increment.
QByteArray encodeStream(const QVector<int> &adc14Values, int startCounter = 0,
                        const QVector<int> &ranges = {}, const QVector<int> &logicValues = {},
                        const QVector<int> &counters = {});

/// A scripted PPK2 peer: records commands, scripts its read stream with real
/// sample words and can be programmed to fail discovery/open/commands/reads.
class FakeProbeGateway : public application::ProbeGateway {
public:
    explicit FakeProbeGateway(application::ManualClock *clock = nullptr,
                              std::optional<application::DeviceIdentity> identity = std::nullopt,
                              std::optional<domain::CalibrationTable> calibration = std::nullopt);
    ~FakeProbeGateway() override;

    // Programmable behaviour (set any time before the call happens).
    QList<QString> discoverPorts = {QStringLiteral("/dev/cu.fakeA"),
                                    QStringLiteral("/dev/cu.fakeB")};
    std::optional<application::GatewayError> discoverError;
    std::optional<application::GatewayError> openError;
    std::shared_ptr<Gate> openGate;
    std::optional<application::GatewayError> readError;
    int readErrorAfter = 0;
    std::map<QString, application::GatewayError> commandErrors;

    // Observability.
    qint64 openCalls = 0;
    qint64 closeCalls = 0;
    qint64 readCalls = 0;
    qint64 readTimeouts = 0;
    qint64 startStreamCalls = 0;
    qint64 stopStreamCalls = 0;

    QList<QString> commandNames() const;
    QList<QVariant> commandsOf(const QString &name) const;
    QList<std::thread::id> commandThreads(const QString &name) const;
    int commandCount() const;

    // ProbeGateway port.
    QList<QString> discover() override;
    void open(const QString &port) override;
    void close() override;
    bool isConnected() const override;
    std::optional<application::DeviceIdentity> identity() const override;
    domain::CalibrationTable calibration() const override;
    void setMode(domain::MeasurementMode mode) override;
    void setSourceVoltage(domain::SourceVoltage voltage) override;
    void setDutPower(bool on) override;
    void setResistorRange(std::optional<int> range) override;
    void setSpikeFiltering(bool on) override;
    void startStream() override;
    void stopStream() override;
    QByteArray readStream(int maxBytes, double timeout) override;

    // Scripting (test thread).
    void scriptStream(const QByteArray &data);
    void failReadsAfter(int successfulReads, application::GatewayError error);
    void failCommand(const QString &name, application::GatewayError error);

private:
    struct Recorded {
        QString name;
        QVariant value;
        std::thread::id thread;
    };

    void record(const QString &name, const QVariant &value = {});
    void guarded(const QString &name, const QVariant &value);

    application::ManualClock *m_clock = nullptr;
    std::optional<application::DeviceIdentity> m_identity;
    domain::CalibrationTable m_calibration;
    mutable std::mutex m_mutex;
    QList<QByteArray> m_rx;
    bool m_connected = false;
    bool m_streaming = false;
    QList<Recorded> m_commands;
};

} // namespace egt::ppk2::infrastructure
