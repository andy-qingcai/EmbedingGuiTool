#include "core/RawSource.h"
#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/imu/application/Dtos.h"
#include "tools/imu/application/Facade.h"
#include "tools/imu/application/Service.h"
#include "tools/imu/application/Worker.h"
#include "tools/imu/domain/AmspProtocol.h"
#include "tools/imu/domain/AttitudeFilter.h"
#include "tools/imu/domain/Commands.h"
#include "tools/imu/domain/Messages.h"
#include "tools/imu/domain/SampleHistory.h"
#include "tools/imu/infrastructure/SerialSourceTransport.h"
#include "tools/imu/infrastructure/Simulator.h"
#include "tools/imu/module.h"
#include "tools/imu/presentation/Bridge.h"
#include "tools/imu/presentation/Chart.h"
#include "tools/imu/presentation/Pane.h"

#include <QtTest>

#include <QComboBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>

#include <cmath>
#include <cstring>
#include <functional>
#include <memory>

using namespace egt::imu;

namespace {

// ------------------------------------------------------------------ builders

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

QByteArray imuPayload(quint32 timeMs, quint16 seq, qint16 gx, qint16 gy, qint16 gz,
                      qint16 ax, qint16 ay, qint16 az, quint16 buttons = 0,
                      qint16 temp = 2500)
{
    QByteArray payload;
    appendU32(payload, timeMs);
    appendU16(payload, seq);
    appendI16(payload, gx);
    appendI16(payload, gy);
    appendI16(payload, gz);
    appendI16(payload, ax);
    appendI16(payload, ay);
    appendI16(payload, az);
    appendU16(payload, buttons);
    appendI16(payload, temp);
    return payload;
}

QByteArray statusPayload(quint8 state, quint8 flags, quint16 fw, quint16 hw, quint16 rate,
                         qint16 temp, quint32 uptime)
{
    QByteArray payload;
    payload.append(static_cast<char>(state));
    payload.append(static_cast<char>(flags));
    appendU16(payload, fw);
    appendU16(payload, hw);
    appendU16(payload, rate);
    appendI16(payload, temp);
    appendU32(payload, uptime);
    return payload;
}

QByteArray ackPayload(quint8 cmdType, quint8 result, quint16 cmdSeq)
{
    QByteArray payload;
    payload.append(static_cast<char>(cmdType));
    payload.append(static_cast<char>(result));
    appendU16(payload, cmdSeq);
    return payload;
}

QByteArray calPayload(quint8 calType, quint8 status, float a, float b, float c, float quality)
{
    QByteArray payload;
    payload.append(static_cast<char>(calType));
    payload.append(static_cast<char>(status));
    appendF32(payload, a);
    appendF32(payload, b);
    appendF32(payload, c);
    appendF32(payload, quality);
    return payload;
}

QByteArray paramPayload(quint16 paramId, quint8 type, quint32 raw)
{
    QByteArray payload;
    appendU16(payload, paramId);
    payload.append(static_cast<char>(type));
    appendU32(payload, raw);
    return payload;
}

QByteArray quatPayload(quint32 timeMs, quint16 seq, qint16 w, qint16 x, qint16 y, qint16 z,
                       quint16 flags)
{
    QByteArray payload;
    appendU32(payload, timeMs);
    appendU16(payload, seq);
    appendI16(payload, w);
    appendI16(payload, x);
    appendI16(payload, y);
    appendI16(payload, z);
    appendU16(payload, flags);
    return payload;
}

QByteArray imuFrame(quint16 seq, quint32 timeMs, qint16 gx = 0, qint16 gy = 0, qint16 gz = 0,
                    qint16 ax = 0, qint16 ay = 0, qint16 az = 1000)
{
    return domain::encodeFrame(static_cast<quint8>(domain::FrameType::ImuData),
                               static_cast<quint8>(seq & 0xFF),
                               imuPayload(timeMs, seq, gx, gy, gz, ax, ay, az));
}

// -------------------------------------------------------------- fake source

class FakeRawSource final : public egt::IRawSource {
public:
    QList<egt::SourceSessionInfo> sessions;
    QList<egt::IRawSourceListener *> listeners;
    QList<QByteArray> sent;
    QStringList closedIds;
    int openCount = 0;
    QString lastEndpoint;
    int lastBaud = 0;
    bool lastCapture = false;

    void addSession(const QString &id, const QString &endpoint, egt::SourceState state,
                    int baud = 460800)
    {
        egt::SourceSessionInfo info;
        info.id = id;
        info.endpoint = endpoint;
        info.baudRate = baud;
        info.state = state;
        sessions.append(info);
    }

    QList<egt::SourceSessionInfo> sourceSessions() const override { return sessions; }

    QString openSession(const egt::SourceOpenRequest &request, QString *error) override
    {
        Q_UNUSED(error);
        ++openCount;
        lastEndpoint = request.endpoint;
        lastBaud = request.baudRate;
        lastCapture = request.capture;
        egt::SourceSessionInfo info;
        info.id = QStringLiteral("opened-1");
        info.endpoint = request.endpoint;
        info.baudRate = request.baudRate;
        info.state = egt::SourceState::Open;
        info.capturing = request.capture;
        sessions.append(info);
        return info.id;
    }

    void closeSession(const QString &sessionId) override
    {
        closedIds.append(sessionId);
        for (int i = sessions.size() - 1; i >= 0; --i) {
            if (sessions.at(i).id == sessionId) {
                sessions.removeAt(i);
            }
        }
    }

    qint64 send(const QString &sessionId, const QByteArray &bytes, QString *error) override
    {
        Q_UNUSED(sessionId);
        Q_UNUSED(error);
        sent.append(bytes);
        return bytes.size();
    }

    bool isEndpointBusy(const QString &endpoint) const override
    {
        for (const egt::SourceSessionInfo &session : sessions) {
            if (session.endpoint == endpoint
                && (session.state == egt::SourceState::Open
                    || session.state == egt::SourceState::Opening)) {
                return true;
            }
        }
        return false;
    }

    void subscribe(egt::IRawSourceListener *listener) override
    {
        if (!listeners.contains(listener)) {
            listeners.append(listener);
        }
    }

    void unsubscribe(egt::IRawSourceListener *listener) override
    {
        listeners.removeAll(listener);
    }

    void shutdown() override {}

    void emitChunk(const QByteArray &bytes, const QString &sessionId = QStringLiteral("s1"))
    {
        egt::RawChunk chunk;
        chunk.sessionId = sessionId;
        chunk.bytes = bytes;
        for (egt::IRawSourceListener *listener : listeners) {
            listener->onRawChunk(chunk);
        }
    }
};

// ------------------------------------------------------------ capturing sink

class CapturingListener final : public application::ImuListener {
public:
    void onSnapshot(const application::ImuSnapshot &snapshot) override
    {
        QMutexLocker locker(&mutex);
        last = snapshot;
        ++snapshotCount;
    }
    void onOutcome(const application::CommandOutcome &outcome) override
    {
        QMutexLocker locker(&mutex);
        outcomes.append(outcome);
    }
    void onLog(const QString &line) override
    {
        QMutexLocker locker(&mutex);
        logs.append(line);
    }

    application::ImuSnapshot snapshot() const
    {
        QMutexLocker locker(&mutex);
        return last;
    }
    int snapshots() const
    {
        QMutexLocker locker(&mutex);
        return snapshotCount;
    }
    int outcomeCount() const
    {
        QMutexLocker locker(&mutex);
        return outcomes.size();
    }
    QList<application::CommandOutcome> outcomeList() const
    {
        QMutexLocker locker(&mutex);
        return outcomes;
    }
    QStringList logList() const
    {
        QMutexLocker locker(&mutex);
        return logs;
    }

    mutable QMutex mutex;
    application::ImuSnapshot last;
    int snapshotCount = 0;
    QList<application::CommandOutcome> outcomes;
    QStringList logs;
};

class ByteSink final : public application::ImuSourcePort::Listener {
public:
    void onSourceBytes(const QByteArray &bytes) override { data.append(bytes); }
    QByteArray data;
};

// --------------------------------------------------------------- fake facade

class FakeImuApi final : public application::ImuApi {
public:
    QList<QString> calls;
    QList<application::SourceChoice> sources;
    application::ImuSnapshot current;
    int subscribeCount = 0;
    QStringList opened;
    bool failAttach = false;

    QList<application::SourceChoice> listSources() override
    {
        calls.append(QStringLiteral("listSources"));
        return sources;
    }
    bool isEndpointBusy(const QString &endpoint) override
    {
        Q_UNUSED(endpoint);
        return false;
    }
    void attachSource(const QString &choiceId) override
    {
        if (failAttach) {
            throw std::runtime_error("attach rejected");
        }
        calls.append(QStringLiteral("attach:%1").arg(choiceId));
    }
    QString openSerial(const QString &endpoint, int baudRate, bool capture) override
    {
        calls.append(QStringLiteral("open:%1:%2:%3")
                         .arg(endpoint)
                         .arg(baudRate)
                         .arg(capture ? 1 : 0));
        return QStringLiteral("opened-1");
    }
    void detachSource() override { calls.append(QStringLiteral("detach")); }
    void startSimulator(int rateHz) override
    {
        calls.append(QStringLiteral("startSimulator:%1").arg(rateHz));
    }
    void stopSimulator() override { calls.append(QStringLiteral("stopSimulator")); }
    bool simulatorActive() const override { return false; }
    void sendCommand(application::CommandAction action, int arg) override
    {
        calls.append(QStringLiteral("command:%1:%2").arg(static_cast<int>(action)).arg(arg));
    }
    application::ImuSnapshot snapshot() override { return current; }
    application::Unsubscribe subscribe(application::ImuListener *listener) override
    {
        Q_UNUSED(listener);
        ++subscribeCount;
        return [] {};
    }
    void shutdown(double timeoutS) override
    {
        Q_UNUSED(timeoutS);
        calls.append(QStringLiteral("shutdown"));
    }
};

// ---------------------------------------------------------------- fake host

class FakeHost final : public egt::IToolHost {
public:
    QList<egt::PaneSpec> panes;
    QStringList errors;
    QStringList logs;
    QString workspacePath;
    egt::ServiceRegistry registry;

    void addPane(const egt::PaneSpec &pane) override { panes.append(pane); }
    void removePane(const QString &id) override { Q_UNUSED(id); }
    void setPaneTitle(const QString &id, const QString &title) override
    {
        Q_UNUSED(id);
        Q_UNUSED(title);
    }
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override { return workspacePath; }
    egt::ServiceRegistry &services() override { return registry; }
};

// ------------------------------------------------------------------- helpers

QList<domain::Frame> framesOf(const QByteArray &bytes, domain::FrameParser *parser = nullptr)
{
    domain::FrameParser local;
    domain::FrameParser &chosen = parser != nullptr ? *parser : local;
    return chosen.feed(bytes);
}

QByteArray payloadOfType(const QByteArray &bytes, quint8 type)
{
    domain::FrameParser parser;
    const QList<domain::Frame> frames = parser.feed(bytes);
    for (const domain::Frame &frame : frames) {
        if (frame.type == type) {
            return frame.payload;
        }
    }
    return {};
}

std::unique_ptr<application::ImuSourcePort> makeSerialPort(egt::IRawSource *source)
{
    return std::unique_ptr<application::ImuSourcePort>(
        new infrastructure::SerialSourceTransport(source));
}

std::unique_ptr<application::SimulatorPort> makeSimulatorPort()
{
    return std::unique_ptr<application::SimulatorPort>(
        new infrastructure::ImuSimulator());
}

} // namespace

class TestImu : public QObject {
    Q_OBJECT

private slots:
    void crcMatchesReferenceVector();
    void frameRoundTrip();
    void parserResyncsAfterGarbageAndCorruption();
    void parserWaitsForTruncatedFrame();
    void decodersRejectWrongLengthAndParseValues();
    void commandBuildersUseDocumentedLayout();
    void historyCountsGapsAndBoundsMemory();
    void attitudeTracksGravityAndGyro();
    void serialTransportAttachesAndOwnsOnlyOpenedSessions();
    void workerAcksAndTimesOut();
    void serviceStreamsFromFakeSource();
    void serviceSendsCommandAndMatchesAck();
    void simulatorProducesParseableFramesAtExpectedRate();
    void simulatorAnswersCommands();
    void bridgeCoalescesSnapshotsAndLogsOverflow();
    void paneDrivesFacadeAndShowsSnapshot();
    void moduleRegistersPaneWithoutHardware();
    void moduleWithoutSerialServiceStillWorks();
};

void TestImu::crcMatchesReferenceVector()
{
    QCOMPARE(domain::crc16CcittFalse(QByteArray()), quint16(0xFFFF));
    QCOMPARE(domain::crc16CcittFalse(QByteArrayLiteral("123456789")), quint16(0x29B1));

    const QByteArray frame = domain::encodeFrame(0x01, 0x07, imuPayload(1234, 7, 1, 2, 3, 4, 5, 6));
    QCOMPARE(frame.size(), 5 + 22 + 2);
    const quint16 crc = domain::crc16CcittFalse(frame.mid(2, frame.size() - 4));
    QCOMPARE(static_cast<quint8>(frame.at(frame.size() - 2)), static_cast<quint8>(crc & 0xFF));
    QCOMPARE(static_cast<quint8>(frame.at(frame.size() - 1)),
             static_cast<quint8>((crc >> 8) & 0xFF));
}

void TestImu::frameRoundTrip()
{
    const QByteArray payload = imuPayload(60000, 1234, 123, -456, 789, 1000, -1000, 900, 0x0005,
                                          -1234);
    const QByteArray bytes = domain::encodeFrame(static_cast<quint8>(domain::FrameType::ImuData),
                                                 9, payload);
    domain::FrameParser parser;
    const QList<domain::Frame> frames = parser.feed(bytes);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().type, quint8(0x01));
    QCOMPARE(frames.first().seq, quint8(9));
    QCOMPARE(frames.first().payload, payload);
    QCOMPARE(parser.frames(), quint64(1));

    const auto sample = domain::decodeImuData(frames.first().payload);
    QVERIFY(sample.has_value());
    QCOMPARE(sample->deviceTimeMs, quint32(60000));
    QCOMPARE(sample->sampleSeq, quint16(1234));
    QCOMPARE(sample->gyroRaw[0], qint16(123));
    QCOMPARE(sample->gyroRaw[1], qint16(-456));
    QCOMPARE(sample->gyroRaw[2], qint16(789));
    QCOMPARE(sample->accelRaw[0], qint16(1000));
    QCOMPARE(sample->accelRaw[1], qint16(-1000));
    QCOMPARE(sample->accelRaw[2], qint16(900));
    QCOMPARE(sample->buttons, quint16(0x0005));
    QVERIFY(qAbs(sample->gyroDps(0) - 1.23) < 1e-9);
    QVERIFY(qAbs(sample->accelG(0) - 1.0) < 1e-9);
    QVERIFY(qAbs(sample->tempC() + 12.34) < 1e-9);

    // Oversized payloads are refused by the one-byte LEN field; 255 is legal
    // and produces the 262-byte maximum frame.
    QVERIFY(domain::encodeFrame(0x01, 0, QByteArray(256, 'x')).isEmpty());
    const QByteArray maximum = domain::encodeFrame(0x7F, 1, QByteArray(255, 'x'));
    QCOMPARE(maximum.size(), 262);
    const QList<domain::Frame> maximumFrames = parser.feed(maximum);
    QCOMPARE(maximumFrames.size(), 1);
    QCOMPARE(maximumFrames.first().payload.size(), 255);
    QCOMPARE(parser.bufferedBytes(), 0);
}

void TestImu::parserResyncsAfterGarbageAndCorruption()
{
    domain::FrameParser parser;
    const QByteArray good = imuFrame(3, 30);
    QList<domain::Frame> frames = parser.feed(QByteArray("\x11\x22\x33", 3) + good);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().seq, quint8(3));
    QVERIFY(parser.discardedBytes() >= 3);
    QCOMPARE(parser.crcErrors(), quint64(0));

    // Corrupt the CRC of one frame; the following valid frame must survive.
    QByteArray corrupted = imuFrame(4, 40);
    corrupted[corrupted.size() - 1] = static_cast<char>(corrupted.at(corrupted.size() - 1) ^ 0x5A);
    const QByteArray second = imuFrame(5, 50);
    parser.reset();
    frames = parser.feed(corrupted + second);
    QCOMPARE(parser.crcErrors(), quint64(1));
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().seq, quint8(5));
    QVERIFY(parser.discardedBytes() > 0);
}

void TestImu::parserWaitsForTruncatedFrame()
{
    domain::FrameParser parser;
    const QByteArray frame = imuFrame(7, 70);
    const QByteArray firstHalf = frame.left(12);
    QVERIFY(parser.feed(firstHalf).isEmpty());
    QCOMPARE(parser.bufferedBytes(), 12);
    const QList<domain::Frame> frames = parser.feed(frame.mid(12));
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().seq, quint8(7));
    QCOMPARE(parser.bufferedBytes(), 0);

    // A lone trailing SOF1 must be kept for the next chunk.
    domain::FrameParser splitSof;
    QVERIFY(splitSof.feed(QByteArray(1, static_cast<char>(domain::kSof1))).isEmpty());
    QCOMPARE(splitSof.bufferedBytes(), 1);
    QCOMPARE(splitSof.feed(frame.mid(1)).size(), 1);
}

void TestImu::decodersRejectWrongLengthAndParseValues()
{
    // STATUS
    const auto status = domain::decodeStatus(statusPayload(2, 0x0A, 0x0102, 0x0042, 200, 2567,
                                                           123456));
    QVERIFY(status.has_value());
    QCOMPARE(status->state, quint8(2));
    QCOMPARE(status->errorFlags, quint8(0x0A));
    QCOMPARE(status->fwMajor(), quint8(0x01));
    QCOMPARE(status->fwMinor(), quint8(0x02));
    QCOMPARE(status->hwId, quint16(0x0042));
    QCOMPARE(status->rateHz, quint16(200));
    QVERIFY(qAbs(status->tempC() - 25.67) < 1e-9);
    QCOMPARE(status->uptimeMs, quint32(123456));
    QVERIFY(!domain::decodeStatus(QByteArray(13, '\0')).has_value());

    // ACK
    const auto ack = domain::decodeAck(ackPayload(0x83, 2, 321));
    QVERIFY(ack.has_value());
    QCOMPARE(ack->cmdType, quint8(0x83));
    QCOMPARE(ack->result, quint8(2));
    QCOMPARE(ack->cmdSeq, quint16(321));
    QVERIFY(!domain::decodeAck(QByteArray(3, '\0')).has_value());

    // CAL_RESULT
    const auto cal = domain::decodeCalResult(calPayload(0, 0, 0.5F, -1.25F, 2.0F, 0.75F));
    QVERIFY(cal.has_value());
    QCOMPARE(cal->calType, quint8(0));
    QCOMPARE(cal->status, quint8(0));
    QCOMPARE(cal->values[0], 0.5F);
    QCOMPARE(cal->values[1], -1.25F);
    QCOMPARE(cal->values[2], 2.0F);
    QCOMPARE(cal->quality, 0.75F);
    QVERIFY(!domain::decodeCalResult(QByteArray(17, '\0')).has_value());

    // PARAM_VALUE (i32 and f32)
    const auto integer = domain::decodeParamValue(paramPayload(1000, 0, 400));
    QVERIFY(integer.has_value());
    QCOMPARE(integer->paramId, quint16(1000));
    QCOMPARE(integer->type, quint8(0));
    QCOMPARE(integer->intValue, qint32(400));
    QByteArray floatRaw;
    appendF32(floatRaw, 0.5F);
    const auto real = domain::decodeParamValue(
        paramPayload(1001, 1, static_cast<quint32>(floatRaw.at(0))
                                     | (static_cast<quint32>(static_cast<quint8>(floatRaw.at(1))) << 8)
                                     | (static_cast<quint32>(static_cast<quint8>(floatRaw.at(2))) << 16)
                                     | (static_cast<quint32>(static_cast<quint8>(floatRaw.at(3))) << 24)));
    QVERIFY(real.has_value());
    QCOMPARE(real->type, quint8(1));
    QCOMPARE(real->floatValue, 0.5F);
    QVERIFY(!domain::decodeParamValue(QByteArray(6, '\0')).has_value());

    // QUAT_DATA
    const auto quat = domain::decodeQuatData(quatPayload(99, 3, 16384, -8192, 0, 4096, 0x0001));
    QVERIFY(quat.has_value());
    QCOMPARE(quat->timeMs, quint32(99));
    QCOMPARE(quat->seq, quint16(3));
    QVERIFY(qAbs(quat->component(0) - 1.0) < 1e-9);
    QVERIFY(qAbs(quat->component(1) + 0.5) < 1e-9);
    QVERIFY(qAbs(quat->component(3) - 0.25) < 1e-9);
    QCOMPARE(quat->flags, quint16(0x0001));
    QVERIFY(!domain::decodeQuatData(QByteArray(15, '\0')).has_value());
}

void TestImu::commandBuildersUseDocumentedLayout()
{
    domain::FrameParser parser;
    QList<domain::Frame> frames = parser.feed(
        domain::buildCommand(domain::CommandCode::GyroCal, 12, 77));
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().type, quint8(0x83));
    QCOMPARE(frames.first().seq, quint8(77));
    QCOMPARE(frames.first().payload, QByteArray("\x03\x0c", 2));

    frames = parser.feed(domain::buildSetParam(static_cast<quint16>(domain::ParamId::RateHz), 400,
                                               78));
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().type, quint8(0x81));
    QCOMPARE(frames.first().payload.size(), 7);
    QCOMPARE(static_cast<quint8>(frames.first().payload.at(0)), quint8(0xE8));
    QCOMPARE(static_cast<quint8>(frames.first().payload.at(1)), quint8(0x03));
    QCOMPARE(static_cast<quint8>(frames.first().payload.at(2)), quint8(0));
    QCOMPARE(static_cast<quint8>(frames.first().payload.at(3)), quint8(0x90));
    QCOMPARE(static_cast<quint8>(frames.first().payload.at(4)), quint8(0x01));

    frames = parser.feed(domain::buildGetParam(static_cast<quint16>(domain::ParamId::AccelRangeG),
                                               79));
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().type, quint8(0x82));
    QCOMPARE(frames.first().payload, QByteArray("\xea\x03", 2));

    QCOMPARE(domain::buildGyroCal(10, 0),
             domain::buildCommand(domain::CommandCode::GyroCal, 10, 0));
}

void TestImu::historyCountsGapsAndBoundsMemory()
{
    domain::SampleHistory history(5);
    QCOMPARE(history.capacity(), 5);
    for (quint16 seq = 1; seq <= 7; ++seq) {
        domain::ImuSample sample;
        sample.sampleSeq = seq;
        sample.deviceTimeMs = static_cast<quint32>((seq - 1) * 5);
        history.add(sample);
    }
    QCOMPARE(history.totalSamples(), quint64(7));
    QCOMPARE(history.size(), 5);
    QCOMPARE(history.latest().sampleSeq, quint16(7));
    QCOMPARE(history.at(0).sampleSeq, quint16(3));
    QCOMPARE(history.lostSamples(), quint64(0));
    QVERIFY(qAbs(history.rateHz() - 200.0) < 0.01);

    // Gap: 7 -> 10 loses 8 and 9.
    domain::ImuSample gap;
    gap.sampleSeq = 10;
    gap.deviceTimeMs = 45;
    history.add(gap);
    QCOMPARE(history.lostSamples(), quint64(2));
    QCOMPARE(history.gapEvents(), quint64(1));

    // A reset-sized jump is counted as a discontinuity, not as 65k lost samples.
    domain::ImuSample reset;
    reset.sampleSeq = 2;
    reset.deviceTimeMs = 50;
    history.add(reset);
    QCOMPARE(history.lostSamples(), quint64(2));
    QCOMPARE(history.seqResets(), quint64(1));

    history.clear();
    QCOMPARE(history.size(), 0);
    QCOMPARE(history.totalSamples(), quint64(0));
    QCOMPARE(history.rateHz(), 0.0);
}

void TestImu::attitudeTracksGravityAndGyro()
{
    domain::ComplementaryAttitude attitude;
    const double flat[3] = {0.0, 0.0, 1.0};
    const double zero[3] = {0.0, 0.0, 0.0};
    attitude.update(zero, flat, 0.005);
    QVERIFY(attitude.initialized());
    QVERIFY(qAbs(attitude.rollDeg()) < 1e-9);
    QVERIFY(qAbs(attitude.pitchDeg()) < 1e-9);

    // 90 degrees of yaw from the gyro integrates exactly at this step size.
    const double yawRate[3] = {0.0, 0.0, 90.0};
    for (int i = 0; i < 200; ++i) {
        attitude.update(yawRate, flat, 0.005);
    }
    QVERIFY(qAbs(attitude.yawDeg() - 90.0) < 0.01);

    // A tilted accelerometer pulls roll toward its gravity angle.
    domain::ComplementaryAttitude tilted;
    const double tiltedAccel[3] = {0.0, 0.5, 0.8660254037844386};
    for (int i = 0; i < 2000; ++i) {
        tilted.update(zero, tiltedAccel, 0.005);
    }
    QVERIFY(qAbs(tilted.rollDeg() - 30.0) < 0.5);

    attitude.reset();
    QVERIFY(!attitude.initialized());
    QCOMPARE(attitude.yawDeg(), 0.0);
}

void TestImu::serialTransportAttachesAndOwnsOnlyOpenedSessions()
{
    FakeRawSource source;
    source.addSession(QStringLiteral("s1"), QStringLiteral("/dev/fake-A"),
                      egt::SourceState::Open);
    source.addSession(QStringLiteral("s2"), QStringLiteral("/dev/fake-B"),
                      egt::SourceState::Opening);
    source.addSession(QStringLiteral("s3"), QStringLiteral("/dev/fake-C"),
                      egt::SourceState::Closed);

    infrastructure::SerialSourceTransport transport(&source);
    ByteSink sink;
    transport.setListener(&sink);
    QCOMPARE(transport.choices().size(), 2);

    QString error;
    QVERIFY(transport.attach(QStringLiteral("s1"), &error));
    QVERIFY(error.isEmpty());
    QCOMPARE(source.listeners.size(), 1);

    source.emitChunk(QByteArrayLiteral("other"), QStringLiteral("s2"));
    source.emitChunk(QByteArrayLiteral("mine"), QStringLiteral("s1"));
    QCOMPARE(sink.data, QByteArrayLiteral("mine"));

    QByteArray sentBytes;
    QCOMPARE(transport.send(QByteArrayLiteral("abc"), &error), qint64(3));
    QCOMPARE(source.sent.size(), 1);
    QCOMPARE(source.sent.first(), QByteArrayLiteral("abc"));

    // Detaching an attached (not owned) session must not close it.
    transport.detach();
    QVERIFY(source.closedIds.isEmpty());
    QVERIFY(source.listeners.isEmpty());

    // Opening through the port creates an owned session with capture enabled.
    const QString openedId =
        transport.openAndAttach(QStringLiteral("/dev/fake-A"), 460800, true, &error);
    QCOMPARE(openedId, QStringLiteral("opened-1"));
    QCOMPARE(source.openCount, 1);
    QCOMPARE(source.lastEndpoint, QStringLiteral("/dev/fake-A"));
    QCOMPARE(source.lastBaud, 460800);
    QVERIFY(source.lastCapture);
    transport.detach();
    QCOMPARE(source.closedIds, QStringList{openedId});

    // Unknown sessions fail without opening anything.
    const int opensBefore = source.openCount;
    QVERIFY(!transport.attach(QStringLiteral("missing"), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(source.openCount, opensBefore);
}

void TestImu::workerAcksAndTimesOut()
{
    QMutex mutex;
    QList<application::CommandOutcome> outcomes;
    int resends = 0;
    int snapshots = 0;
    application::ImuWorker::Hooks hooks;
    hooks.onSnapshot = [&mutex, &snapshots](const application::ImuSnapshot &) {
        QMutexLocker locker(&mutex);
        ++snapshots;
    };
    hooks.onOutcome = [&mutex, &outcomes](const application::CommandOutcome &outcome) {
        QMutexLocker locker(&mutex);
        outcomes.append(outcome);
    };
    hooks.onLog = [](const QString &) {};
    hooks.onResend = [&mutex, &resends](const QByteArray &) {
        QMutexLocker locker(&mutex);
        ++resends;
    };

    application::ImuWorker worker(hooks, 40, 1, 20);
    worker.start();

    const QByteArray frame =
        domain::buildCommand(domain::CommandCode::StartStream, 0, 11);
    QVERIFY(worker.trackCommand(application::CommandAction::StartStream, 0x83, 11, frame));
    worker.ingest(domain::encodeFrame(static_cast<quint8>(domain::FrameType::Ack), 1,
                                      ackPayload(0x83, 0, 11)));
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        QMutexLocker locker(&mutex);
        return !outcomes.isEmpty();
    }(), 2000);
    {
        QMutexLocker locker(&mutex);
        QCOMPARE(outcomes.size(), 1);
        QCOMPARE(outcomes.first().kind, application::OutcomeKind::AckOk);
    }

    // No ACK: one retry, then a timeout outcome.
    const QByteArray second =
        domain::buildCommand(domain::CommandCode::SaveParams, 0, 12);
    QVERIFY(worker.trackCommand(application::CommandAction::SaveParams, 0x83, 12, second));
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        QMutexLocker locker(&mutex);
        return outcomes.size() >= 2;
    }(), 2000);
    {
        QMutexLocker locker(&mutex);
        QCOMPARE(outcomes.size(), 2);
        QCOMPARE(outcomes.last().kind, application::OutcomeKind::Timeout);
        QCOMPARE(resends, 1);
        QVERIFY(snapshots >= 1);
    }
    QVERIFY(worker.stop(2.0));
    QVERIFY(worker.snapshot().hasSource == false);
}

void TestImu::serviceStreamsFromFakeSource()
{
    FakeRawSource source;
    source.addSession(QStringLiteral("s1"), QStringLiteral("/dev/fake-A"),
                      egt::SourceState::Open);
    application::ImuService service(makeSerialPort(&source), makeSimulatorPort());
    CapturingListener listener;
    const application::Unsubscribe unsubscribe = service.subscribe(&listener);

    QVERIFY(!service.snapshot().hasSource);
    service.attachSource(QStringLiteral("s1"));
    QCOMPARE(source.openCount, 0);
    QVERIFY(service.snapshot().hasSource);
    QVERIFY(service.snapshot().sourceLabel.contains(QStringLiteral("/dev/fake-A")));

    QByteArray batch;
    for (quint16 seq = 0; seq < 10; ++seq) {
        batch.append(imuFrame(seq, static_cast<quint32>(seq) * 5, 100, -100, 50, 0, 0, 1000));
    }
    source.emitChunk(batch);
    QTRY_VERIFY_WITH_TIMEOUT(listener.snapshot().samples >= 10, 3000);
    {
        const application::ImuSnapshot snapshot = listener.snapshot();
        QCOMPARE(snapshot.samples, quint64(10));
        QCOMPARE(snapshot.lostSamples, quint64(0));
        QVERIFY(qAbs(snapshot.rateHz - 200.0) < 1.0);
        QVERIFY(qAbs(snapshot.gyroDps[0] - 1.0) < 1e-9);
        QVERIFY(qAbs(snapshot.accelNormG - 1.0) < 1e-3);
        QVERIFY(snapshot.streamActive);
        QVERIFY(!snapshot.window.isEmpty());
    }

    // Sequence jump 9 -> 15 loses five samples.
    source.emitChunk(imuFrame(15, 75));
    QTRY_VERIFY_WITH_TIMEOUT(listener.snapshot().samples >= 11, 3000);
    QCOMPARE(listener.snapshot().lostSamples, quint64(5));

    // Truncated stream: a partial frame followed by the rest still decodes.
    const QByteArray split = imuFrame(16, 80);
    source.emitChunk(split.left(9));
    source.emitChunk(split.mid(9));
    QTRY_VERIFY_WITH_TIMEOUT(listener.snapshot().samples >= 12, 3000);

    service.detachSource();
    QVERIFY(!service.snapshot().hasSource);
    service.shutdown();
    unsubscribe();
}

void TestImu::serviceSendsCommandAndMatchesAck()
{
    FakeRawSource source;
    source.addSession(QStringLiteral("s1"), QStringLiteral("/dev/fake-A"),
                      egt::SourceState::Open);
    application::ImuService service(makeSerialPort(&source), makeSimulatorPort());
    CapturingListener listener;
    const application::Unsubscribe unsubscribe = service.subscribe(&listener);
    service.attachSource(QStringLiteral("s1"));

    service.sendCommand(application::CommandAction::StartStream);
    QCOMPARE(source.sent.size(), 1);
    domain::FrameParser parser;
    const QList<domain::Frame> sentFrames = parser.feed(source.sent.first());
    QCOMPARE(sentFrames.size(), 1);
    QCOMPARE(sentFrames.first().type, quint8(0x83));
    QCOMPARE(sentFrames.first().payload, QByteArray("\x00\x00", 2));
    const quint8 seq = sentFrames.first().seq;

    source.emitChunk(domain::encodeFrame(static_cast<quint8>(domain::FrameType::Ack), 0,
                                         ackPayload(0x83, 0, seq)));
    QTRY_VERIFY_WITH_TIMEOUT(listener.outcomeCount() >= 1, 3000);
    QCOMPARE(listener.outcomeList().first().kind, application::OutcomeKind::AckOk);
    QVERIFY(listener.outcomeList().first().text.contains(QStringLiteral("开始数据流")));

    // A rejected ACK surfaces the device result.
    service.sendCommand(application::CommandAction::GyroCal, 12);
    QCOMPARE(source.sent.size(), 2);
    const QList<domain::Frame> calFrames = parser.feed(source.sent.last());
    QCOMPARE(calFrames.size(), 1);
    QCOMPARE(calFrames.first().payload, QByteArray("\x03\x0c", 2));
    source.emitChunk(domain::encodeFrame(static_cast<quint8>(domain::FrameType::Ack), 0,
                                         ackPayload(0x83, 2, calFrames.first().seq)));
    QTRY_VERIFY_WITH_TIMEOUT(listener.outcomeCount() >= 2, 3000);
    QCOMPARE(listener.outcomeList().last().kind, application::OutcomeKind::AckRejected);
    QVERIFY(listener.outcomeList().last().text.contains(QStringLiteral("BUSY")));

    service.shutdown();
    unsubscribe();
}

void TestImu::simulatorProducesParseableFramesAtExpectedRate()
{
    infrastructure::ImuSimulator simulator;
    ByteSink sink;
    simulator.setListener(&sink);
    simulator.start(200);
    simulator.pump(200);
    simulator.stop();

    domain::FrameParser parser;
    const QList<domain::Frame> frames = parser.feed(sink.data);
    QCOMPARE(parser.crcErrors(), quint64(0));
    int imuCount = 0;
    int statusCount = 0;
    QList<domain::ImuSample> samples;
    for (const domain::Frame &frame : frames) {
        if (frame.type == static_cast<quint8>(domain::FrameType::ImuData)) {
            ++imuCount;
            const auto sample = domain::decodeImuData(frame.payload);
            QVERIFY(sample.has_value());
            QCOMPARE(sample->deviceTimeMs, quint32(imuCount - 1) * 5);
            QCOMPARE(sample->sampleSeq, quint16(imuCount - 1));
            QVERIFY(qAbs(sample->accelNormG() - 1.0) < 0.01);
            samples.append(*sample);
        } else if (frame.type == static_cast<quint8>(domain::FrameType::Status)) {
            ++statusCount;
            const auto status = domain::decodeStatus(frame.payload);
            QVERIFY(status.has_value());
            QCOMPARE(status->rateHz, quint16(200));
        }
    }
    QCOMPARE(imuCount, 200);
    QVERIFY(statusCount >= 2);

    domain::SampleHistory history;
    for (const domain::ImuSample &sample : samples) {
        history.add(sample);
    }
    QVERIFY(qAbs(history.rateHz() - 200.0) < 0.1);
    QCOMPARE(history.lostSamples(), quint64(0));

    // 50 Hz configuration.
    infrastructure::ImuSimulator slow;
    ByteSink slowSink;
    slow.setListener(&slowSink);
    slow.start(50);
    slow.pump(50);
    slow.stop();
    domain::FrameParser slowParser;
    QList<domain::ImuSample> slowSamples;
    for (const domain::Frame &frame : slowParser.feed(slowSink.data)) {
        if (frame.type == static_cast<quint8>(domain::FrameType::ImuData)) {
            const auto sample = domain::decodeImuData(frame.payload);
            QVERIFY(sample.has_value());
            slowSamples.append(*sample);
        }
    }
    QCOMPARE(slowSamples.size(), 50);
    QCOMPARE(slowSamples.last().deviceTimeMs, quint32(49 * 20));
    domain::SampleHistory slowHistory;
    for (const domain::ImuSample &sample : slowSamples) {
        slowHistory.add(sample);
    }
    QVERIFY(qAbs(slowHistory.rateHz() - 50.0) < 0.1);
}

void TestImu::simulatorAnswersCommands()
{
    infrastructure::ImuSimulator simulator;
    ByteSink sink;
    simulator.setListener(&sink);
    simulator.start(200);
    sink.data.clear();

    const QByteArray start =
        domain::buildCommand(domain::CommandCode::StartStream, 0, 42);
    QCOMPARE(simulator.send(start), static_cast<qint64>(start.size()));
    const auto startAck = domain::decodeAck(payloadOfType(sink.data, 0x03));
    QVERIFY(startAck.has_value());
    QCOMPARE(startAck->cmdType, quint8(0x83));
    QCOMPARE(startAck->result, quint8(0));
    QCOMPARE(startAck->cmdSeq, quint16(42));
    QVERIFY(simulator.streaming());

    sink.data.clear();
    simulator.send(domain::buildCommand(domain::CommandCode::StopStream, 0, 43));
    QVERIFY(!simulator.streaming());
    const auto stopAck = domain::decodeAck(payloadOfType(sink.data, 0x03));
    QVERIFY(stopAck.has_value());
    QCOMPARE(stopAck->cmdSeq, quint16(43));

    // GYRO_CAL: 5 units = 500 ms; 100 samples at 200 Hz.
    sink.data.clear();
    simulator.send(domain::buildCommand(domain::CommandCode::GyroCal, 5, 44));
    QVERIFY(simulator.calibrating());
    QVERIFY(domain::decodeAck(payloadOfType(sink.data, 0x03)).has_value());
    simulator.pump(200);
    const QByteArray calPayloadBytes = payloadOfType(sink.data, 0x04);
    const auto cal = domain::decodeCalResult(calPayloadBytes);
    QVERIFY(cal.has_value());
    QCOMPARE(cal->calType, quint8(0));
    QCOMPARE(cal->status, quint8(0));
    QVERIFY(cal->quality > 0.0F);
    QVERIFY(!simulator.calibrating());

    // GET_PARAM answers with PARAM_VALUE instead of ACK.
    sink.data.clear();
    simulator.send(domain::buildGetParam(static_cast<quint16>(domain::ParamId::RateHz), 45));
    const auto param = domain::decodeParamValue(payloadOfType(sink.data, 0x05));
    QVERIFY(param.has_value());
    QCOMPARE(param->paramId, quint16(1000));
    QCOMPARE(param->intValue, qint32(200));

    // SET_PARAM(rate_hz=400) changes the generated rate.
    simulator.send(domain::buildSetParam(static_cast<quint16>(domain::ParamId::RateHz), 400, 46));
    QCOMPARE(simulator.rateHz(), 400);
    QVERIFY(domain::decodeAck(payloadOfType(sink.data, 0x03)).has_value());
    simulator.stop();
}

void TestImu::bridgeCoalescesSnapshotsAndLogsOverflow()
{
    presentation::ImuBridge bridge(4, 20);
    QSignalSpy snapshots(&bridge, &presentation::ImuBridge::snapshotChanged);
    QSignalSpy outcomes(&bridge, &presentation::ImuBridge::outcomeReady);
    QSignalSpy logs(&bridge, &presentation::ImuBridge::logLine);
    QSignalSpy overflow(&bridge, &presentation::ImuBridge::overflowNotice);

    application::ImuSnapshot first;
    first.samples = 1;
    application::ImuSnapshot second;
    second.samples = 2;
    bridge.onSnapshot(first);
    bridge.onSnapshot(second);
    QCOMPARE(bridge.pending(), 1);

    application::CommandOutcome outcome;
    outcome.text = QStringLiteral("ACK");
    bridge.onOutcome(outcome);
    bridge.onLog(QStringLiteral("line"));

    bridge.start();
    QTRY_COMPARE_WITH_TIMEOUT(snapshots.count(), 1, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(outcomes.count(), 1, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(logs.count(), 1, 2000);
    QCOMPARE(snapshots.first().first().value<application::ImuSnapshot>().samples, quint64(2));

    // With a full queue and no flush, the oldest non-snapshot event is dropped.
    for (int i = 0; i < 8; ++i) {
        bridge.onLog(QStringLiteral("flood %1").arg(i));
    }
    QVERIFY(bridge.pending() <= 4);
    bridge.stop();
    QMetaObject::invokeMethod(&bridge, "flush", Qt::DirectConnection);
    QTRY_VERIFY_WITH_TIMEOUT(overflow.count() >= 1, 2000);
}

void TestImu::paneDrivesFacadeAndShowsSnapshot()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    Settings settings(temp.filePath(QStringLiteral("egt.ini")));
    FakeImuApi api;
    api.sources = {application::SourceChoice{QStringLiteral("s1"),
                                             QStringLiteral("/dev/fake-A @ 460800 baud"), 460800,
                                             true}};
    presentation::ImuPane pane(&api, &settings);

    QVERIFY(api.calls.contains(QStringLiteral("listSources")));
    QCOMPARE(pane.sourceCombo->count(), 2); // placeholder + one session

    pane.sourceCombo->setCurrentIndex(1);
    pane.attachButton->click();
    QVERIFY(api.calls.contains(QStringLiteral("attach:s1")));
    QCOMPARE(settings.stringValue(QStringLiteral("imu/source")), QStringLiteral("s1"));

    pane.simRateCombo->setCurrentIndex(pane.simRateCombo->findData(50));
    pane.simStartButton->click();
    QVERIFY(api.calls.contains(QStringLiteral("startSimulator:50")));
    QCOMPARE(settings.intValue(QStringLiteral("imu/rate")), 50);

    application::ImuSnapshot snapshot;
    snapshot.hasSource = true;
    snapshot.simulator = true;
    snapshot.sourceLabel = QStringLiteral("内置模拟器");
    snapshot.streamActive = true;
    snapshot.hasSample = true;
    snapshot.lastSample = *domain::decodeImuData(
        imuPayload(1000, 7, 123, -45, 6, 10, 20, 980, 1, 2512));
    for (int axis = 0; axis < 3; ++axis) {
        snapshot.gyroDps[axis] = snapshot.lastSample.gyroDps(axis);
        snapshot.accelG[axis] = snapshot.lastSample.accelG(axis);
    }
    snapshot.accelNormG = snapshot.lastSample.accelNormG();
    snapshot.tempC = snapshot.lastSample.tempC();
    snapshot.attitudeDeg[0] = 1.5;
    snapshot.attitudeDeg[1] = -2.5;
    snapshot.attitudeDeg[2] = 30.0;
    snapshot.rateHz = 199.8;
    snapshot.samples = 40;
    snapshot.lostSamples = 2;
    snapshot.crcErrors = 1;
    snapshot.badFrames = 3;
    snapshot.hasStatus = true;
    snapshot.deviceState = 2;
    snapshot.errorFlags = 0x02;
    snapshot.fwVersion = 0x0102;
    snapshot.hwId = 0x0042;
    snapshot.deviceRateHz = 200;
    snapshot.uptimeMs = 12345;
    snapshot.lastOutcome = QStringLiteral("开始数据流：ACK OK");
    snapshot.window = {snapshot.lastSample, snapshot.lastSample};
    pane.applySnapshot(snapshot);

    QCOMPARE(pane.gyroLabels[0]->text(), QStringLiteral("1.23"));
    QCOMPARE(pane.gyroLabels[1]->text(), QStringLiteral("-0.45"));
    QCOMPARE(pane.accelLabels[2]->text(), QStringLiteral("0.980"));
    QCOMPARE(pane.rateLabel->text(), QStringLiteral("199.8"));
    QCOMPARE(pane.deviceRateLabel->text(), QStringLiteral("200"));
    QCOMPARE(pane.seqLabel->text(), QStringLiteral("7"));
    QCOMPARE(pane.lostLabel->text(), QStringLiteral("2"));
    QCOMPARE(pane.crcLabel->text(), QStringLiteral("1"));
    QCOMPARE(pane.badFrameLabel->text(), QStringLiteral("3"));
    QVERIFY(pane.deviceStateLabel->text().contains(QStringLiteral("STREAMING")));
    QVERIFY(pane.errorFlagsLabel->text().contains(QStringLiteral("crc_err_rx")));
    QVERIFY(pane.versionLabel->text().contains(QStringLiteral("v1.2")));
    QCOMPARE(pane.rollLabel->text(), QStringLiteral("1.5"));
    QCOMPARE(pane.pitchLabel->text(), QStringLiteral("-2.5"));
    QCOMPARE(pane.yawLabel->text(), QStringLiteral("30.0"));
    QVERIFY(pane.lastOutcomeLabel->text().contains(QStringLiteral("ACK OK")));
    QVERIFY(pane.sourceStatus->text().contains(QStringLiteral("模拟")));
    QCOMPARE(pane.gyroChart->sampleCount(), 2);
    QCOMPARE(pane.accelChart->sampleCount(), 2);

    pane.gyroCalSpin->setValue(12);
    pane.gyroCalButton->click();
    QVERIFY(api.calls.contains(QStringLiteral("command:3:12")));

    application::CommandOutcome timeout;
    timeout.kind = application::OutcomeKind::Timeout;
    timeout.text = QStringLiteral("陀螺校准：等待 ACK 超时");
    pane.applyOutcome(timeout);
    QVERIFY(pane.lastOutcomeLabel->text().contains(QStringLiteral("超时")));
    QVERIFY(pane.errorLabel->text().contains(QStringLiteral("超时")));
    QVERIFY(pane.logView->toPlainText().contains(QStringLiteral("超时")));

    pane.showOverflow(5);
    QVERIFY(pane.logView->toPlainText().contains(QStringLiteral("溢出")));

    pane.detachButton->click();
    QVERIFY(api.calls.contains(QStringLiteral("detach")));
}

void TestImu::moduleRegistersPaneWithoutHardware()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    FakeRawSource source;
    source.addSession(QStringLiteral("s1"), QStringLiteral("/dev/fake-A"),
                      egt::SourceState::Open);
    FakeHost host;
    host.workspacePath = temp.path();
    std::shared_ptr<egt::IRawSource> raw = std::shared_ptr<egt::IRawSource>(
        &source, [](egt::IRawSource *) {});
    host.registry.add<egt::IRawSource>(raw);
    host.registry.add<Settings>(std::make_shared<Settings>(temp.filePath(QStringLiteral("x.ini"))));

    const std::unique_ptr<egt::IToolModule> module = egt::createImuModule();
    QCOMPARE(module->id(), QStringLiteral("imu"));
    QCOMPARE(module->title(), QStringLiteral("IMU 调试"));
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.first().id, QStringLiteral("imu.main"));
    QCOMPARE(host.panes.first().title, QStringLiteral("IMU 调试"));
    QCOMPARE(source.openCount, 0);
    QCOMPARE(source.listeners.size(), 0);
    QVERIFY(host.errors.isEmpty());

    QWidget *pane = host.panes.first().create(nullptr);
    QVERIFY(pane != nullptr);
    delete pane;

    module->deactivate();
    module->deactivate();
    QCOMPARE(source.openCount, 0);
    QCOMPARE(source.closedIds.size(), 0);
}

void TestImu::moduleWithoutSerialServiceStillWorks()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    FakeHost host;
    host.workspacePath = temp.path();
    host.registry.add<Settings>(std::make_shared<Settings>(temp.filePath(QStringLiteral("y.ini"))));

    const std::unique_ptr<egt::IToolModule> module = egt::createImuModule();
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QVERIFY(host.errors.isEmpty());
    QVERIFY(host.logs.join(QLatin1Char('\n')).contains(QStringLiteral("模拟器")));
    module->deactivate();
}

QTEST_MAIN(TestImu)
#include "tst_imu.moc"
