#pragma once

#include "tools/imu/application/Ports.h"
#include "tools/imu/domain/AmspProtocol.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>

class QTimer;

namespace egt::imu::infrastructure {

/// Deterministic AMSP device simulator.
///
/// It generates the same frame types a real device sends (IMU_DATA at 50/200 Hz,
/// periodic STATUS, ACK/CAL_RESULT/PARAM_VALUE answers to host commands) with a
/// fixed, timestamp-derived motion profile - no random source, so tests can
/// assert exact rates and counts. The QTimer only paces real-time generation;
/// `pump()` is the deterministic core used by tests.
class ImuSimulator final : public QObject, public application::SimulatorPort {
public:
    explicit ImuSimulator(QObject *parent = nullptr);
    ~ImuSimulator() override;

    void setListener(application::ImuSourcePort::Listener *listener) override;
    void start(int rateHz) override;
    void stop() override;
    bool isRunning() const override;
    qint64 send(const QByteArray &bytes) override;
    QString label() const override;

    // Deterministic hooks (no event loop required).
    void pump(int samples);
    int rateHz() const { return m_rate; }
    quint64 sampleIndex() const { return m_sampleIndex; }
    bool streaming() const { return m_streaming; }
    bool calibrating() const { return m_calRemainingSamples >= 0; }

private:
    void tick();
    void emitBytes(const QByteArray &bytes);
    void handleHostFrame(const domain::Frame &frame, QByteArray *response);
    void handleCommand(const domain::Frame &frame, QByteArray *response);
    void startCalibration(quint8 calType, quint8 durationUnits);
    void appendAck(QByteArray *response, quint8 cmdType, quint8 result, quint16 cmdSeq);
    QByteArray makeImuFrame();
    QByteArray makeStatusFrame();
    QByteArray makeCalResultFrame();
    QByteArray makeParamFrame(quint16 paramId, qint32 value);

    QTimer *m_timer = nullptr;
    QElapsedTimer m_clock;
    application::ImuSourcePort::Listener *m_listener = nullptr;
    int m_rate = 200;
    quint64 m_sampleIndex = 0;
    quint8 m_seq = 0;
    bool m_streaming = true;
    quint8 m_errorFlags = 0;

    int m_calRemainingSamples = -1;
    quint8 m_calType = 0;
    float m_calValues[3] = {0.0F, 0.0F, 0.0F};
    float m_calQuality = 0.0F;
};

} // namespace egt::imu::infrastructure
