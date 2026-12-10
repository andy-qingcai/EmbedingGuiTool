#pragma once

#include "tools/ppk2/application/clock.h"
#include "tools/ppk2/application/ports.h"

#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

namespace egt::ppk2::infrastructure {

/// Real/mock-agnostic PPK2 gateway: one device, bytes and command frames only.
///
/// Ported from the verified ppk2_mcp PPK2Device onto the EGT ports: the same
/// discovery-by-probing and session state, but every failure is a GatewayError
/// with an explicit kind. The gateway never interprets sample words and never
/// sends the 0x20 RESET frame (it re-enumerates USB).
class Ppk2Gateway : public application::ProbeGateway {
public:
    explicit Ppk2Gateway(application::SerialPortFactory factory, double portTimeout = 0.2,
                         std::function<QStringList()> candidates = {},
                         application::Clock *clock = nullptr, double metadataTimeout = 3.0,
                         double probeBudget = 0.6);
    ~Ppk2Gateway() override;

    QList<QString> discover() override;
    void open(const QString &port) override;
    void close() override;
    bool isConnected() const override;
    std::optional<domain::DeviceIdentity> identity() const override;
    domain::CalibrationTable calibration() const override;

    void setMode(domain::MeasurementMode mode) override;
    void setSourceVoltage(domain::SourceVoltage voltage) override;
    void setDutPower(bool on) override;
    void setResistorRange(std::optional<int> range) override;
    void setSpikeFiltering(bool on) override;

    void startStream() override;
    void stopStream() override;
    QByteArray readStream(int maxBytes, double timeout) override;

private:
    application::SerialBytePort *requirePort(const QString &action) const;
    void writeFrame(application::SerialBytePort *port, const QByteArray &frame,
                    const QString &action);
    bool probeAnswers(application::SerialBytePort *port);
    std::pair<domain::DeviceIdentity, domain::CalibrationTable> readMetadata(
        application::SerialBytePort *port, const QString &portName);
    bool isSessionPort(const QString &name) const;
    application::GatewayError openError(const QString &port, const std::exception &error) const;
    application::GatewayError ioError(const QString &action,
                                      const application::BytePortError &error) const;
    static void closeQuietly(application::SerialBytePort *port);

    application::SerialPortFactory m_factory;
    double m_portTimeout = 0.2;
    std::function<QStringList()> m_candidates;
    application::Clock *m_clock = nullptr;
    std::unique_ptr<application::Clock> m_ownedClock;
    double m_metadataTimeout = 3.0;
    double m_probeBudget = 0.6;

    std::shared_ptr<application::SerialBytePort> m_port;
    QString m_portName = QStringLiteral("session");
    std::optional<domain::DeviceIdentity> m_identity;
    domain::CalibrationTable m_calibration;
    std::optional<domain::MeasurementMode> m_mode;
    std::optional<int> m_vddMv;
    bool m_streaming = false;
};

} // namespace egt::ppk2::infrastructure
