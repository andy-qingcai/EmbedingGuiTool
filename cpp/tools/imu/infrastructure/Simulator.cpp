#include "tools/imu/infrastructure/Simulator.h"

#include "tools/imu/domain/AmspProtocol.h"
#include "tools/imu/domain/Commands.h"
#include "tools/imu/domain/Messages.h"

#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace egt::imu::infrastructure {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

void appendU16(QByteArray &bytes, quint16 value)
{
    bytes.append(static_cast<char>(value & 0xFF));
    bytes.append(static_cast<char>((value >> 8) & 0xFF));
}

void appendI16(QByteArray &bytes, qint16 value)
{
    appendU16(bytes, static_cast<quint16>(value));
}

void appendU32(QByteArray &bytes, quint32 value)
{
    bytes.append(static_cast<char>(value & 0xFF));
    bytes.append(static_cast<char>((value >> 8) & 0xFF));
    bytes.append(static_cast<char>((value >> 16) & 0xFF));
    bytes.append(static_cast<char>((value >> 24) & 0xFF));
}

void appendF32(QByteArray &bytes, float value)
{
    quint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32(bytes, bits);
}

qint16 clampI16(double value)
{
    const double rounded = std::round(value);
    return static_cast<qint16>(std::clamp(rounded, -32767.0, 32767.0));
}

QString labelText()
{
    return QStringLiteral("内置模拟器");
}

} // namespace

ImuSimulator::ImuSimulator(QObject *parent) : QObject(parent)
{
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, [this] { tick(); });
}

ImuSimulator::~ImuSimulator()
{
    stop();
}

void ImuSimulator::setListener(application::ImuSourcePort::Listener *listener)
{
    m_listener = listener;
}

void ImuSimulator::start(int rateHz)
{
    m_rate = std::clamp(rateHz, 50, 1000);
    m_sampleIndex = 0;
    m_seq = 0;
    m_streaming = true;
    m_errorFlags = 0;
    m_calRemainingSamples = -1;
    m_clock.start();
    m_timer->setInterval(std::max(2, 1000 / m_rate));
    m_timer->start();
    emitBytes(makeStatusFrame());
}

void ImuSimulator::stop()
{
    m_timer->stop();
    m_streaming = false;
}

bool ImuSimulator::isRunning() const
{
    return m_timer->isActive();
}

QString ImuSimulator::label() const
{
    return labelText();
}

void ImuSimulator::tick()
{
    const qint64 target = (m_clock.elapsed() * m_rate) / 1000;
    const qint64 due = target - static_cast<qint64>(m_sampleIndex);
    if (due <= 0) {
        return;
    }
    // Cap catch-up after a suspend so a long stall does not emit a huge burst.
    const int count = static_cast<int>(std::min<qint64>(due, m_rate));
    pump(count);
}

void ImuSimulator::pump(int samples)
{
    if (samples <= 0) {
        return;
    }
    QByteArray batch;
    const quint64 statusEvery = static_cast<quint64>(std::max(1, m_rate / 2));
    for (int i = 0; i < samples; ++i) {
        if (m_streaming) {
            batch.append(makeImuFrame());
        }
        ++m_sampleIndex;

        if (m_calRemainingSamples >= 0) {
            --m_calRemainingSamples;
            if (m_calRemainingSamples < 0) {
                batch.append(makeCalResultFrame());
                m_calType = 0;
                m_calValues[0] = m_calValues[1] = m_calValues[2] = 0.0F;
                m_calQuality = 0.0F;
            }
        }
        if (m_sampleIndex % statusEvery == 0) {
            batch.append(makeStatusFrame());
        }
    }
    emitBytes(batch);
}

QByteArray ImuSimulator::makeImuFrame()
{
    const double t = static_cast<double>(m_sampleIndex) / m_rate;
    const double gyro[3] = {
        25.0 + 120.0 * std::sin(2.0 * kPi * 0.15 * t),
        35.0 * std::cos(2.0 * kPi * 0.25 * t),
        20.0 * std::sin(2.0 * kPi * 0.40 * t),
    };
    const double pitchRad = 20.0 * kDegToRad * std::sin(2.0 * kPi * 0.10 * t);
    const double rollRad = 15.0 * kDegToRad * std::sin(2.0 * kPi * 0.07 * t);
    const double accel[3] = {
        -std::sin(pitchRad),
        std::sin(rollRad) * std::cos(pitchRad),
        std::cos(rollRad) * std::cos(pitchRad),
    };

    QByteArray payload;
    payload.reserve(22);
    appendU32(payload, static_cast<quint32>((m_sampleIndex * 1000) / m_rate));
    appendU16(payload, static_cast<quint16>(m_sampleIndex & 0xFFFF));
    for (int axis = 0; axis < 3; ++axis) {
        appendI16(payload, clampI16(gyro[axis] / 0.01));
    }
    for (int axis = 0; axis < 3; ++axis) {
        appendI16(payload, clampI16(accel[axis] / 0.001));
    }
    quint16 buttons = 0;
    if (static_cast<int>(t / 2.0) % 2 == 1) {
        buttons |= 0x0001; // left
    }
    if (static_cast<int>(t / 3.0) % 2 == 1) {
        buttons |= 0x0002; // right
    }
    appendU16(payload, buttons);
    appendI16(payload, static_cast<qint16>(std::lround(2500.0 + 80.0
                                                       * std::sin(2.0 * kPi * 0.01 * t))));
    return domain::encodeFrame(static_cast<quint8>(domain::FrameType::ImuData), m_seq++, payload);
}

QByteArray ImuSimulator::makeStatusFrame()
{
    QByteArray payload;
    payload.reserve(14);
    const quint8 state = m_calRemainingSamples >= 0
                             ? 3
                             : (m_streaming ? 2 : 1);
    payload.append(static_cast<char>(state));
    payload.append(static_cast<char>(m_errorFlags));
    appendU16(payload, 0x0100); // fw 1.0
    appendU16(payload, 0x0001); // hw id
    appendU16(payload, static_cast<quint16>(m_rate));
    const double t = static_cast<double>(m_sampleIndex) / m_rate;
    appendI16(payload,
              static_cast<qint16>(std::lround(2500.0 + 80.0 * std::sin(2.0 * kPi * 0.01 * t))));
    appendU32(payload, static_cast<quint32>((m_sampleIndex * 1000) / m_rate));
    return domain::encodeFrame(static_cast<quint8>(domain::FrameType::Status), m_seq++, payload);
}

QByteArray ImuSimulator::makeCalResultFrame()
{
    QByteArray payload;
    payload.reserve(18);
    payload.append(static_cast<char>(m_calType));
    payload.append(static_cast<char>(0)); // success
    for (int axis = 0; axis < 3; ++axis) {
        appendF32(payload, m_calValues[axis]);
    }
    appendF32(payload, m_calQuality);
    return domain::encodeFrame(static_cast<quint8>(domain::FrameType::CalResult), m_seq++, payload);
}

QByteArray ImuSimulator::makeParamFrame(quint16 paramId, qint32 value)
{
    QByteArray payload;
    payload.reserve(7);
    appendU16(payload, paramId);
    payload.append(static_cast<char>(0)); // i32
    appendU32(payload, static_cast<quint32>(value));
    return domain::encodeFrame(static_cast<quint8>(domain::FrameType::ParamValue), m_seq++,
                               payload);
}

void ImuSimulator::appendAck(QByteArray *response, quint8 cmdType, quint8 result, quint16 cmdSeq)
{
    QByteArray payload;
    payload.reserve(4);
    payload.append(static_cast<char>(cmdType));
    payload.append(static_cast<char>(result));
    appendU16(payload, cmdSeq);
    response->append(
        domain::encodeFrame(static_cast<quint8>(domain::FrameType::Ack), m_seq++, payload));
}

void ImuSimulator::startCalibration(quint8 calType, quint8 durationUnits)
{
    const quint8 units = durationUnits == 0 ? 10 : durationUnits;
    m_calType = calType;
    m_calRemainingSamples = std::max(1, static_cast<int>(units) * 100 * m_rate / 1000);
    if (calType == 0) {
        m_calValues[0] = 0.12F;
        m_calValues[1] = -0.08F;
        m_calValues[2] = 0.05F;
        m_calQuality = 0.92F;
    } else {
        m_calValues[0] = 0.010F;
        m_calValues[1] = -0.020F;
        m_calValues[2] = 0.005F;
        m_calQuality = 0.88F;
    }
}

qint64 ImuSimulator::send(const QByteArray &bytes)
{
    domain::FrameParser parser;
    const QList<domain::Frame> frames = parser.feed(bytes);
    QByteArray response;
    for (const domain::Frame &frame : frames) {
        handleHostFrame(frame, &response);
    }
    if (!response.isEmpty()) {
        emitBytes(response);
    }
    return bytes.size();
}

void ImuSimulator::handleHostFrame(const domain::Frame &frame, QByteArray *response)
{
    switch (static_cast<domain::FrameType>(frame.type)) {
    case domain::FrameType::Command:
        handleCommand(frame, response);
        break;
    case domain::FrameType::SetParam: {
        if (frame.payload.size() != 7) {
            appendAck(response, frame.type, 3, frame.seq);
            return;
        }
        const quint16 paramId = static_cast<quint16>(
            static_cast<quint8>(frame.payload.at(0))
            | (static_cast<quint16>(static_cast<quint8>(frame.payload.at(1))) << 8));
        const quint8 type = static_cast<quint8>(frame.payload.at(2));
        const quint32 raw = static_cast<quint32>(static_cast<quint8>(frame.payload.at(3)))
            | (static_cast<quint32>(static_cast<quint8>(frame.payload.at(4))) << 8)
            | (static_cast<quint32>(static_cast<quint8>(frame.payload.at(5))) << 16)
            | (static_cast<quint32>(static_cast<quint8>(frame.payload.at(6))) << 24);
        if (type == 0 && paramId == static_cast<quint16>(domain::ParamId::RateHz)) {
            m_rate = std::clamp(static_cast<int>(static_cast<qint32>(raw)), 50, 1000);
            if (m_timer->isActive()) {
                m_timer->setInterval(std::max(2, 1000 / m_rate));
            }
        }
        appendAck(response, frame.type, 0, frame.seq);
        response->append(makeStatusFrame());
        break;
    }
    case domain::FrameType::GetParam: {
        if (frame.payload.size() != 2) {
            return;
        }
        const quint16 paramId = static_cast<quint16>(
            static_cast<quint8>(frame.payload.at(0))
            | (static_cast<quint16>(static_cast<quint8>(frame.payload.at(1))) << 8));
        qint32 value = 0;
        switch (static_cast<domain::ParamId>(paramId)) {
        case domain::ParamId::RateHz:
            value = m_rate;
            break;
        case domain::ParamId::GyroRangeDps:
            value = 500;
            break;
        case domain::ParamId::AccelRangeG:
            value = 4;
            break;
        case domain::ParamId::StreamRaw:
            value = 1;
            break;
        default:
            value = 0;
            break;
        }
        response->append(makeParamFrame(paramId, value));
        break;
    }
    default:
        break;
    }
}

void ImuSimulator::handleCommand(const domain::Frame &frame, QByteArray *response)
{
    if (frame.payload.size() != 2) {
        appendAck(response, frame.type, 3, frame.seq);
        return;
    }
    const quint8 code = static_cast<quint8>(frame.payload.at(0));
    const quint8 arg = static_cast<quint8>(frame.payload.at(1));
    bool stateChanged = false;
    switch (static_cast<domain::CommandCode>(code)) {
    case domain::CommandCode::StartStream:
        m_streaming = true;
        appendAck(response, frame.type, 0, frame.seq);
        stateChanged = true;
        break;
    case domain::CommandCode::StopStream:
        m_streaming = false;
        appendAck(response, frame.type, 0, frame.seq);
        stateChanged = true;
        break;
    case domain::CommandCode::SaveParams:
        appendAck(response, frame.type, 0, frame.seq);
        break;
    case domain::CommandCode::GyroCal:
        appendAck(response, frame.type, 0, frame.seq);
        startCalibration(0, arg);
        stateChanged = true;
        break;
    case domain::CommandCode::AccelCal:
        appendAck(response, frame.type, 0, frame.seq);
        startCalibration(1, arg);
        stateChanged = true;
        break;
    case domain::CommandCode::SoftReset:
        appendAck(response, frame.type, 0, frame.seq);
        m_streaming = false;
        m_sampleIndex = 0;
        m_seq = 0;
        m_calRemainingSamples = -1;
        m_errorFlags = 0;
        stateChanged = true;
        break;
    case domain::CommandCode::ClearErrors:
        m_errorFlags = 0;
        appendAck(response, frame.type, 0, frame.seq);
        stateChanged = true;
        break;
    case domain::CommandCode::Recenter:
        appendAck(response, frame.type, 0, frame.seq);
        stateChanged = true;
        break;
    default:
        appendAck(response, frame.type, 3, frame.seq);
        break;
    }
    if (stateChanged) {
        response->append(makeStatusFrame());
    }
}

void ImuSimulator::emitBytes(const QByteArray &bytes)
{
    if (m_listener != nullptr && !bytes.isEmpty()) {
        m_listener->onSourceBytes(bytes);
    }
}

} // namespace egt::imu::infrastructure
