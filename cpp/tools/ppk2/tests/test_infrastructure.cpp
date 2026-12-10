#include "support.h"
#include "tools/ppk2/application/service.h"
#include "tools/ppk2/domain/protocol.h"
#include "tools/ppk2/infrastructure/gateway.h"
#include "tools/ppk2/infrastructure/mock_device.h"
#include "tools/ppk2/infrastructure/npz_capture.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <cstring>
#include <limits>
#include <memory>

using egt::ppk2::application::BytePortError;
using egt::ppk2::application::BytePortErrorKind;
using egt::ppk2::application::CaptureError;
using egt::ppk2::application::GatewayError;
using egt::ppk2::application::GatewayErrorKind;
using egt::ppk2::application::SampleBatch;
using egt::ppk2::application::SerialBytePort;
using egt::ppk2::domain::CalibrationTable;
using egt::ppk2::domain::CaptureMeta;
using egt::ppk2::domain::MeasurementMode;
using egt::ppk2::domain::SourceVoltage;
using egt::ppk2::infrastructure::MockPortFactory;
using egt::ppk2::infrastructure::NpzCaptureRepository;
using egt::ppk2::infrastructure::Ppk2Gateway;
using egt::ppk2::infrastructure::readNpzCapture;
using egt::ppk2::infrastructure::validateCaptureId;
using egt::ppk2::test::waitUntil;

class TestInfrastructure : public QObject {
    Q_OBJECT
private slots:
    // gateway over a scripted byte port
    void openReadsMetadataAndExposesIdentity();
    void openMissingPortIsOpenFailed();
    void openInvalidValueIsOpenFailed();
    void openFactoryGatewayErrorPropagates();
    void openTruncatedMetadataTimesOutAndCloses();
    void openTwiceReplacesTheSession();
    void discoverFindsAnsweringAndSkipsSilentAndUnopenable();
    void discoverAllSilentReturnsEmpty();
    void discoverCandidateFailureIsIo();
    void commandsWriteExpectedFrames();
    void commandsRequireConnection();
    void setModeDuringStreamingRejected();
    void resistorAutoRangeReissuesCurrentMode();
    void writeFailureIsIo();
    void startStopStreamFramesAndInputReset();
    void readStreamAccumulatesAndStopsAtMax();
    void readStreamTimeoutReturnsEmpty();
    void readStreamDeviceLostIsClassified();
    void closeIsIdempotentAndNeverSendsReset();

    // mock device integration
    void mockDiscoverReturnsOnlyTheAnsweringPort();
    void mockDiscoverLeavesTheConnectedPortAlone();
    void mockOpenOnSilentPortTimesOut();
    void mockOpenReadsIdentityAndReopeningWorks();
    void mockStreamGrowsOverTimeAndCounterStaysContinuous();
    void mockStopStopsTheStream();
    void mockCommandsDriveTheDeviceState();
    void shutdownWhileStreamingLandsAnNpz();

    // npz capture
    void startCreatesRunDirAndSpool();
    void runDirNameComesFromTheClock();
    void spoolRecordLayoutIsFixedWidth();
    void appendUpdatesMetaCounts();
    void updateMetaAppliesSelectedFieldsAndRejectsUnknown();
    void finalizeWritesNpzRemovesSpoolAndRoundTrips();
    void finalizeEmptyCaptureProducesEmptyArrays();
    void finalizeCorruptSpoolKeepsSpoolAndRaises();
    void finalizeExistingNpzKeepsSpoolAndRaises();
    void appendAndFinalizeAfterFinalizeRaise();
    void abortKeepsSpoolAndBlocksFurtherAppends();
    void abortAfterFinalizeRaises();
    void invalidCaptureIdsRejected();
    void startRefusesExistingSpool();
    void startRefusesExistingNpz();
    void readCaptureRejectsMissingFile();
};

namespace {

class FakeBytePort : public SerialBytePort {
public:
    QByteArray rx;
    QHash<QByteArray, QByteArray> replies;
    QByteArray written;
    std::optional<BytePortErrorKind> readError;
    std::optional<BytePortErrorKind> writeError;
    double timeout = 0.2;
    int resetCalls = 0;
    bool closed = false;

    int write(const QByteArray &data) override
    {
        if (writeError.has_value()) {
            throw BytePortError(*writeError, QStringLiteral("fake write failure"));
        }
        written += data;
        if (replies.contains(data)) {
            rx += replies.value(data);
        }
        return data.size();
    }

    QByteArray read(int size) override
    {
        if (readError.has_value()) {
            throw BytePortError(*readError, QStringLiteral("fake read failure"));
        }
        if (rx.isEmpty()) {
            QThread::msleep(2); // bounded poll, never a busy spin
            return {};
        }
        const QByteArray out = rx.left(size);
        rx.remove(0, size);
        return out;
    }

    int inWaiting() const override { return rx.size(); }
    void resetInputBuffer() override
    {
        ++resetCalls;
        rx.clear();
    }
    void close() override { closed = true; }
    void setTimeout(double seconds) override { timeout = seconds; }
};

const char *kTestMetadata =
    "Calibrated: 1\n"
    "VDD: 3300\n"
    "HW: 4242\n"
    "mode: 1\n"
    "IA: 60\n"
    "END\n";

struct GatewayEnv {
    QHash<QString, std::shared_ptr<FakeBytePort>> ports;
    std::unique_ptr<Ppk2Gateway> gateway;

    explicit GatewayEnv(QStringList candidates = {})
    {
        auto factory = [this](const QString &port, double timeout)
            -> std::shared_ptr<SerialBytePort> {
            if (!ports.contains(port)) {
                throw BytePortError(BytePortErrorKind::OpenFailed,
                                    QStringLiteral("missing fake port"));
            }
            ports.value(port)->setTimeout(timeout);
            return ports.value(port);
        };
        auto provider = [candidates] { return candidates; };
        gateway = std::make_unique<Ppk2Gateway>(factory, 0.05, provider, nullptr, 0.2, 0.15);
    }
};

std::shared_ptr<FakeBytePort> connectedPort()
{
    auto port = std::make_shared<FakeBytePort>();
    port->replies.insert(QByteArray("\x19", 1), QByteArray(kTestMetadata));
    return port;
}

CaptureMeta makeMeta(const QString &id = QStringLiteral("cap_a"))
{
    CaptureMeta meta;
    meta.captureId = id;
    meta.mode = QStringLiteral("AMPERE");
    meta.vddMv = 3000;
    meta.sampleRate = 30000.0;
    meta.nSamples = 0;
    meta.startedAt = 1'700'000'000.0;
    meta.durationS = 0.0;
    meta.missedSamples = 1;
    meta.calibrated = false;
    meta.hwCode = 45299;
    return meta;
}

SampleBatch captureBatch(qint64 start, const QVector<float> &currents, const QByteArray &logic)
{
    return SampleBatch(start, currents, logic, 0, 0);
}

QByteArray readAllBytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

} // namespace

// ---- gateway over a scripted byte port -------------------------------------------

void TestInfrastructure::openReadsMetadataAndExposesIdentity()
{
    GatewayEnv env({QStringLiteral("P1")});
    env.ports.insert(QStringLiteral("P1"), connectedPort());
    env.gateway->open(QStringLiteral("P1"));
    QVERIFY(env.gateway->isConnected());
    QCOMPARE(env.ports.value(QStringLiteral("P1"))->written, QByteArray("\x19", 1));
    const auto identity = env.gateway->identity();
    QVERIFY(identity.has_value());
    QCOMPARE(identity->calibrated, true);
    QCOMPARE(identity->vddMv, 3300);
    QCOMPARE(identity->hwCode.value_or(0), 4242);
    QCOMPARE(identity->firmwareMode.value_or(0), 1);
    QCOMPARE(env.gateway->calibration().r[0], 1031.64); // official default
    env.gateway->close();
}

void TestInfrastructure::openMissingPortIsOpenFailed()
{
    GatewayEnv env({});
    bool threw = false;
    try {
        env.gateway->open(QStringLiteral("P1"));
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::OpenFailed;
    }
    QVERIFY(threw);
    QVERIFY(!env.gateway->identity().has_value());
}

void TestInfrastructure::openInvalidValueIsOpenFailed()
{
    auto factory = [](const QString &, double) -> std::shared_ptr<SerialBytePort> {
        throw std::runtime_error("invalid port value");
    };
    Ppk2Gateway gateway(factory, 0.05, [] { return QStringList{}; });
    bool threw = false;
    try {
        gateway.open(QStringLiteral("P1"));
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::OpenFailed;
    }
    QVERIFY(threw);
}

void TestInfrastructure::openFactoryGatewayErrorPropagates()
{
    auto factory = [](const QString &, double) -> std::shared_ptr<SerialBytePort> {
        throw GatewayError(GatewayErrorKind::DeviceLost, QStringLiteral("设备已断开"));
    };
    Ppk2Gateway gateway(factory, 0.05, [] { return QStringList{}; });
    bool threw = false;
    try {
        gateway.open(QStringLiteral("P1"));
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::DeviceLost;
    }
    QVERIFY(threw);
}

void TestInfrastructure::openTruncatedMetadataTimesOutAndCloses()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = std::make_shared<FakeBytePort>();
    port->replies.insert(QByteArray("\x19", 1), QByteArray("Calibrated: 1\n"));
    env.ports.insert(QStringLiteral("P1"), port);
    bool threw = false;
    try {
        env.gateway->open(QStringLiteral("P1"));
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::Timeout;
    }
    QVERIFY(threw);
    QVERIFY(port->closed);
    QVERIFY(!env.gateway->isConnected());
}

void TestInfrastructure::openTwiceReplacesTheSession()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    env.gateway->open(QStringLiteral("P1"));
    QVERIFY(env.gateway->isConnected());
    QVERIFY(port->written.contains(QByteArray("\x19", 1)));
    env.gateway->close();
}

void TestInfrastructure::discoverFindsAnsweringAndSkipsSilentAndUnopenable()
{
    const QStringList candidates = {QStringLiteral("ANSWER"), QStringLiteral("SILENT"),
                                    QStringLiteral("GONE")};
    GatewayEnv env(candidates);
    auto answering = connectedPort();
    auto silent = std::make_shared<FakeBytePort>();
    env.ports.insert(QStringLiteral("ANSWER"), answering);
    env.ports.insert(QStringLiteral("SILENT"), silent);
    QVERIFY(env.gateway->discover() == QList<QString>{QStringLiteral("ANSWER")});
    QVERIFY(answering->written.contains(QByteArray("\x19", 1)));
    QVERIFY(answering->closed);
    QVERIFY(silent->closed);
}

void TestInfrastructure::discoverAllSilentReturnsEmpty()
{
    GatewayEnv env({QStringLiteral("S1"), QStringLiteral("S2")});
    env.ports.insert(QStringLiteral("S1"), std::make_shared<FakeBytePort>());
    env.ports.insert(QStringLiteral("S2"), std::make_shared<FakeBytePort>());
    QVERIFY(env.gateway->discover().isEmpty());
}

void TestInfrastructure::discoverCandidateFailureIsIo()
{
    auto factory = [](const QString &, double) -> std::shared_ptr<SerialBytePort> {
        return std::make_shared<FakeBytePort>();
    };
    Ppk2Gateway gateway(factory, 0.05, []() -> QStringList {
        throw std::runtime_error("enumeration exploded");
    });
    bool threw = false;
    try {
        gateway.discover();
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::Io;
    }
    QVERIFY(threw);
}

void TestInfrastructure::commandsWriteExpectedFrames()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    env.gateway->setMode(MeasurementMode::Ampere);
    env.gateway->setMode(MeasurementMode::Source);
    env.gateway->setSourceVoltage(SourceVoltage(3000));
    env.gateway->setDutPower(true);
    env.gateway->setDutPower(false);
    env.gateway->setResistorRange(2);
    env.gateway->setSpikeFiltering(true);
    env.gateway->setSpikeFiltering(false);
    QByteArray expected("\x19", 1);
    expected += QByteArray("\x11\x01", 2);
    expected += QByteArray("\x11\x02", 2);
    expected += QByteArray("\x0d\x0b\xb8", 3);
    expected += QByteArray("\x0c\x01", 2);
    expected += QByteArray("\x0c\x00", 2);
    expected += QByteArray("\x12\x02", 2);
    expected += QByteArray("\x15", 1);
    expected += QByteArray("\x16", 1);
    QCOMPARE(port->written, expected);
    env.gateway->close();
}

void TestInfrastructure::commandsRequireConnection()
{
    GatewayEnv env({});
    bool threw = false;
    auto expectInvalid = [&threw](const std::function<void()> &call) {
        threw = false;
        try {
            call();
        } catch (const egt::ppk2::domain::InvalidSessionState &) {
            threw = true;
        }
        QVERIFY(threw);
    };
    expectInvalid([&] { env.gateway->setMode(MeasurementMode::Ampere); });
    expectInvalid([&] { env.gateway->setSourceVoltage(SourceVoltage(3000)); });
    expectInvalid([&] { env.gateway->setDutPower(true); });
    expectInvalid([&] { env.gateway->setResistorRange(1); });
    expectInvalid([&] { env.gateway->setSpikeFiltering(true); });
    expectInvalid([&] { env.gateway->startStream(); });
    expectInvalid([&] { env.gateway->stopStream(); });
    expectInvalid([&] { env.gateway->readStream(16, 0.1); });
}

void TestInfrastructure::setModeDuringStreamingRejected()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    env.gateway->startStream();
    bool threw = false;
    try {
        env.gateway->setMode(MeasurementMode::Source);
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
    env.gateway->stopStream();
    env.gateway->setMode(MeasurementMode::Source); // allowed again after stop
    env.gateway->close();
}

void TestInfrastructure::resistorAutoRangeReissuesCurrentMode()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    bool threw = false;
    try {
        env.gateway->setResistorRange(std::nullopt); // mode still unknown
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
    env.gateway->setMode(MeasurementMode::Source);
    port->written.clear();
    env.gateway->setResistorRange(std::nullopt);
    QCOMPARE(port->written, QByteArray("\x11\x02", 2));
    env.gateway->close();
}

void TestInfrastructure::writeFailureIsIo()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    port->writeError = BytePortErrorKind::Io;
    bool threw = false;
    try {
        env.gateway->setDutPower(true);
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::Io;
    }
    QVERIFY(threw);
    env.gateway->close();
}

void TestInfrastructure::startStopStreamFramesAndInputReset()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    env.gateway->startStream();
    QCOMPARE(port->written.right(1), QByteArray("\x06", 1));
    QVERIFY(port->resetCalls >= 1);
    env.gateway->stopStream();
    QCOMPARE(port->written.right(1), QByteArray("\x07", 1));
    env.gateway->close();
}

void TestInfrastructure::readStreamAccumulatesAndStopsAtMax()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    QByteArray payload;
    for (int i = 0; i < 256; ++i) {
        payload.append(static_cast<char>(i & 0xFF));
    }
    port->rx = payload;
    QCOMPARE(env.gateway->readStream(64, 1.0).size(), 64);
    QCOMPARE(env.gateway->readStream(1000, 0.05).size(), 192);
    env.gateway->close();
}

void TestInfrastructure::readStreamTimeoutReturnsEmpty()
{
    GatewayEnv env({QStringLiteral("P1")});
    env.ports.insert(QStringLiteral("P1"), connectedPort());
    env.gateway->open(QStringLiteral("P1"));
    QElapsedTimer timer;
    timer.start();
    QCOMPARE(env.gateway->readStream(100, 0.1), QByteArray());
    QVERIFY(timer.elapsed() >= 90); // waited, did not invent data
    env.gateway->close();
}

void TestInfrastructure::readStreamDeviceLostIsClassified()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    port->readError = BytePortErrorKind::DeviceLost;
    port->rx = QByteArray("\x01\x02\x03\x04", 4);
    bool threw = false;
    try {
        env.gateway->readStream(16, 0.5);
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::DeviceLost;
    }
    QVERIFY(threw);
    env.gateway->close();
}

void TestInfrastructure::closeIsIdempotentAndNeverSendsReset()
{
    GatewayEnv env({QStringLiteral("P1")});
    auto port = connectedPort();
    env.ports.insert(QStringLiteral("P1"), port);
    env.gateway->open(QStringLiteral("P1"));
    env.gateway->setMode(MeasurementMode::Ampere);
    env.gateway->startStream();
    env.gateway->close();
    env.gateway->close();
    QVERIFY(!env.gateway->isConnected());
    QVERIFY(!env.gateway->identity().has_value());
    QVERIFY(!port->written.contains(QByteArray("\x20", 1)));
    bool threw = false;
    try {
        env.gateway->setDutPower(true);
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
}

// ---- mock device integration ------------------------------------------------------

void TestInfrastructure::mockDiscoverReturnsOnlyTheAnsweringPort()
{
    auto factory = MockPortFactory::defaultPair();
    Ppk2Gateway gateway([factory](const QString &port, double timeout) {
        return factory->open(port, timeout);
    }, 0.2, [factory] { return factory->candidatePorts(); }, nullptr, 1.0);
    const auto ports = gateway.discover();
    QVERIFY(ports == QList<QString>{QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA)});
}

void TestInfrastructure::mockDiscoverLeavesTheConnectedPortAlone()
{
    auto factory = MockPortFactory::defaultPair();
    Ppk2Gateway gateway([factory](const QString &port, double timeout) {
        return factory->open(port, timeout);
    }, 0.2, [factory] { return factory->candidatePorts(); }, nullptr, 1.0);
    gateway.open(QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA));
    auto mock = factory->ports().value(
        QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA));
    const int before = mock->written().size();
    QVERIFY(gateway.discover()
            == QList<QString>{QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA)});
    QCOMPARE(mock->written().size(), before); // no 0x19 pushed into an open session
    QVERIFY(!mock->isClosed());
    QVERIFY(gateway.isConnected());
    gateway.setMode(MeasurementMode::Ampere);
    bool sawMode = false;
    for (const QByteArray &frame : mock->written()) {
        sawMode = sawMode || frame.startsWith(QByteArray("\x11", 1));
    }
    QVERIFY(sawMode);
    gateway.close();
}

void TestInfrastructure::mockOpenOnSilentPortTimesOut()
{
    auto factory = MockPortFactory::defaultPair();
    Ppk2Gateway gateway([factory](const QString &port, double timeout) {
        return factory->open(port, timeout);
    }, 0.2, [factory] { return factory->candidatePorts(); }, nullptr, 0.3);
    bool threw = false;
    try {
        gateway.open(QString::fromLatin1(egt::ppk2::infrastructure::kMockPortB));
    } catch (const GatewayError &error) {
        threw = error.kind() == GatewayErrorKind::Timeout;
    }
    QVERIFY(threw);
    QVERIFY(!gateway.isConnected());
}

void TestInfrastructure::mockOpenReadsIdentityAndReopeningWorks()
{
    auto factory = MockPortFactory::defaultPair();
    Ppk2Gateway gateway([factory](const QString &port, double timeout) {
        return factory->open(port, timeout);
    }, 0.2, [factory] { return factory->candidatePorts(); }, nullptr, 1.0);
    const QString portA = QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA);
    gateway.open(portA);
    QVERIFY(gateway.isConnected());
    const auto identity = gateway.identity();
    QVERIFY(identity.has_value());
    QCOMPARE(identity->calibrated, false);
    QCOMPARE(identity->hwCode.value_or(0), 45299);
    QCOMPARE(identity->vddMv, 5000);
    QCOMPARE(identity->firmwareMode.value_or(0), 1);
    const auto r = gateway.calibration().r;
    QVERIFY(std::abs(r[0] - 1031.64) < 1e-9);
    QVERIFY(std::abs(r[4] - 0.043) < 1e-12);
    gateway.close();
    QVERIFY(!gateway.isConnected());
    gateway.open(portA); // the factory must reopen the closed mock port
    QVERIFY(gateway.isConnected());
    gateway.close();
}

void TestInfrastructure::mockStreamGrowsOverTimeAndCounterStaysContinuous()
{
    auto factory = MockPortFactory::defaultPair();
    Ppk2Gateway gateway([factory](const QString &port, double timeout) {
        return factory->open(port, timeout);
    }, 0.2, [factory] { return factory->candidatePorts(); }, nullptr, 1.0);
    const QString portA = QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA);
    gateway.open(portA);
    gateway.setMode(MeasurementMode::Ampere);
    gateway.startStream();
    egt::ppk2::domain::SampleStreamParser parser;
    QVector<egt::ppk2::domain::SampleWord> words;
    int total = 0;
    QElapsedTimer timer;
    timer.start();
    while (total < 40000 && timer.elapsed() < 3000) {
        const QByteArray data = gateway.readStream(16384, 0.2);
        if (!data.isEmpty()) {
            words += parser.feed(data);
            total += data.size();
        }
    }
    QVERIFY(total >= 40000);
    QVERIFY(words.size() >= 10000);
    QVERIFY(timer.elapsed() > 50); // real time passed: the stream flows at 100 kSa/s
    int missed = 0;
    for (int i = 1; i < words.size(); ++i) {
        missed += egt::ppk2::domain::counterGap(words.at(i - 1).counter, words.at(i).counter);
    }
    QCOMPARE(missed, 0);
    gateway.stopStream();
    gateway.close();
}

void TestInfrastructure::mockStopStopsTheStream()
{
    auto factory = MockPortFactory::defaultPair();
    Ppk2Gateway gateway([factory](const QString &port, double timeout) {
        return factory->open(port, timeout);
    }, 0.2, [factory] { return factory->candidatePorts(); }, nullptr, 1.0);
    gateway.open(QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA));
    gateway.startStream();
    int total = 0;
    QElapsedTimer timer;
    timer.start();
    while (total < 8000 && timer.elapsed() < 3000) {
        const QByteArray data = gateway.readStream(8192, 0.2);
        total += data.size();
    }
    QVERIFY(total >= 8000);
    gateway.stopStream();
    gateway.readStream(65536, 0.3); // drain bytes already in flight
    QCOMPARE(gateway.readStream(65536, 0.3), QByteArray());
    gateway.close();
}

void TestInfrastructure::mockCommandsDriveTheDeviceState()
{
    auto factory = MockPortFactory::defaultPair();
    Ppk2Gateway gateway([factory](const QString &port, double timeout) {
        return factory->open(port, timeout);
    }, 0.2, [factory] { return factory->candidatePorts(); }, nullptr, 1.0);
    const QString portA = QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA);
    gateway.open(portA);
    gateway.setMode(MeasurementMode::Source);
    gateway.setSourceVoltage(SourceVoltage(3300));
    gateway.setDutPower(true);
    gateway.setResistorRange(2);
    gateway.setSpikeFiltering(false);
    const auto mock = factory->ports().value(portA);
    const auto state = mock->state();
    QVERIFY(state.mode == MeasurementMode::Source);
    QCOMPARE(state.vddMv, 3300);
    QVERIFY(state.dutPower);
    QCOMPARE(state.resistorRange.value_or(-1), 2);
    QVERIFY(!state.spikeFiltering);
    gateway.close();
    bool sawReset = false;
    for (const QByteArray &frame : mock->written()) {
        sawReset = sawReset || frame.startsWith(QByteArray("\x20", 1));
    }
    QVERIFY(!sawReset);
}

void TestInfrastructure::shutdownWhileStreamingLandsAnNpz()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    auto factory = MockPortFactory::defaultPair();
    auto gateway = std::make_unique<Ppk2Gateway>(
        [factory](const QString &port, double timeout) {
            return factory->open(port, timeout);
        },
        0.2, [factory] { return factory->candidatePorts(); }, nullptr, 1.0);
    auto repository = std::make_unique<NpzCaptureRepository>(temp.path());
    auto *repositoryRaw = repository.get();
    egt::ppk2::application::Ppk2Service service(std::move(gateway), std::move(repository));
    service.connectPort(QString::fromLatin1(egt::ppk2::infrastructure::kMockPortA));
    QVERIFY(waitUntil([&service] {
        return service.snapshot().state == egt::ppk2::application::ProbeState::Connected;
    }));
    service.setMode(MeasurementMode::Ampere);
    QVERIFY(waitUntil([&service] {
        return service.snapshot().mode == MeasurementMode::Ampere;
    }));
    service.startMeasurement();
    QVERIFY(waitUntil([&service] {
        return service.snapshot().state == egt::ppk2::application::ProbeState::Streaming;
    }));
    QVERIFY(waitUntil([&service] { return service.snapshot().stats.nSamples > 100; }, 5000));
    service.shutdown(5.0);
    const QString runDir = repositoryRaw->runDir();
    QVERIFY(!runDir.isEmpty());
    const QStringList files = QDir(runDir).entryList({QStringLiteral("*.npz")}, QDir::Files);
    QCOMPARE(files.size(), 1);
    const auto capture = readNpzCapture(QDir(runDir).filePath(files.first()));
    QVERIFY(capture.meta.nSamples > 100);
    QCOMPARE(static_cast<qint64>(capture.currentUa.size()), capture.meta.nSamples);
    QCOMPARE(static_cast<qint64>(capture.logic.size()), capture.meta.nSamples);
    QCOMPARE(capture.meta.mode, QStringLiteral("AMPERE"));
    QCOMPARE(capture.meta.path, QDir(runDir).filePath(files.first()));
}

// ---- npz capture ------------------------------------------------------------------

void TestInfrastructure::startCreatesRunDirAndSpool()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    QVERIFY(!repository.runDir().isEmpty());
    QCOMPARE(QFileInfo(repository.runDir()).absolutePath(),
             QFileInfo(temp.path() + QStringLiteral("/sessions")).absoluteFilePath());
    QVERIFY(QFileInfo::exists(writer->captureId().isEmpty()
                                  ? QString()
                                  : repository.runDir() + QStringLiteral("/cap_a.ppk2spool")));
    QCOMPARE(writer->captureId(), QStringLiteral("cap_a"));
    QCOMPARE(writer->meta().nSamples, qint64(0));
    QCOMPARE(QFileInfo(repository.runDir() + QStringLiteral("/cap_a.npz")).absolutePath(),
             QFileInfo(repository.runDir()).absoluteFilePath());
}

void TestInfrastructure::runDirNameComesFromTheClock()
{
    QTemporaryDir temp;
    egt::ppk2::application::ManualClock clock;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"), &clock);
    repository.start(makeMeta());
    const QString expected = QStringLiteral("ppk2_")
        + QDateTime::fromMSecsSinceEpoch(1'700'000'000'000LL)
              .toString(QStringLiteral("yyyyMMdd_HHmmss"));
    QCOMPARE(QFileInfo(repository.runDir()).fileName(), expected);
}

void TestInfrastructure::spoolRecordLayoutIsFixedWidth()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->append(captureBatch(0, {1.5F}, QByteArray(1, 7)));
    const QByteArray raw = readAllBytes(repository.runDir() + QStringLiteral("/cap_a.ppk2spool"));
    QCOMPARE(raw.size(), 5);
    float value = 0.0F;
    const quint32 bits = static_cast<quint8>(raw.at(0))
        | (static_cast<quint32>(static_cast<quint8>(raw.at(1))) << 8)
        | (static_cast<quint32>(static_cast<quint8>(raw.at(2))) << 16)
        | (static_cast<quint32>(static_cast<quint8>(raw.at(3))) << 24);
    std::memcpy(&value, &bits, sizeof(value));
    QCOMPARE(value, 1.5F);
    QCOMPARE(static_cast<quint8>(raw.at(4)), quint8(7));
}

void TestInfrastructure::appendUpdatesMetaCounts()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->append(captureBatch(0, {1.0F, 2.0F, 3.0F}, QByteArray("\0\0\1", 3)));
    writer->append(captureBatch(3, {4.0F, 5.0F, 6.0F, 7.0F}, QByteArray("\1\1\0\0", 4)));
    QCOMPARE(writer->meta().nSamples, qint64(7));
    QCOMPARE(writer->meta().nSamples, qint64(7));
    QCOMPARE(writer->meta().sampleRate, 30000.0);
    QVERIFY(std::abs(writer->meta().durationS - 7.0 / 100000.0) < 1e-9);
}

void TestInfrastructure::updateMetaAppliesSelectedFieldsAndRejectsUnknown()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->updateMeta({{QStringLiteral("vdd_mv"), 4200},
                        {QStringLiteral("missed_samples"), 9},
                        {QStringLiteral("calibrated"), true}});
    const auto meta = writer->meta();
    QCOMPARE(meta.vddMv, 4200);
    QCOMPARE(meta.missedSamples, qint64(9));
    QCOMPARE(meta.calibrated, true);
    bool threw = false;
    try {
        writer->updateMeta({{QStringLiteral("nonsense_field"), 1}});
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestInfrastructure::finalizeWritesNpzRemovesSpoolAndRoundTrips()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta(QStringLiteral("cap_round")));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    writer->append(captureBatch(0, {1.5F, nan, -0.25F, 1234.5F},
                                QByteArray("\1\0\1\0", 4)));
    writer->append(captureBatch(4, {9.0F}, QByteArray("\1", 1)));
    const QString path = writer->finalize();
    QCOMPARE(path, repository.runDir() + QStringLiteral("/cap_round.npz"));
    QVERIFY(QFileInfo::exists(path));
    QVERIFY(!QFileInfo::exists(repository.runDir() + QStringLiteral("/cap_round.ppk2spool")));

    const auto capture = readNpzCapture(path);
    QCOMPARE(capture.meta.captureId, QStringLiteral("cap_round"));
    QCOMPARE(capture.meta.nSamples, qint64(5));
    QCOMPARE(capture.meta.missedSamples, qint64(1));
    QCOMPARE(capture.meta.path, path);
    QVERIFY(std::abs(capture.meta.durationS - 5.0 / 100000.0) < 1e-9);
    QCOMPARE(capture.currentUa.size(), 5);
    QCOMPARE(capture.currentUa.at(0), 1.5F);
    QVERIFY(std::isnan(capture.currentUa.at(1)));
    QCOMPARE(capture.currentUa.at(2), -0.25F);
    QCOMPARE(capture.currentUa.at(3), 1234.5F);
    QCOMPARE(capture.currentUa.at(4), 9.0F);
    QCOMPARE(capture.logic, QByteArray("\1\0\1\0\1", 5));
}

void TestInfrastructure::finalizeEmptyCaptureProducesEmptyArrays()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta(QStringLiteral("cap_empty")));
    const QString path = writer->finalize();
    const auto capture = readNpzCapture(path);
    QCOMPARE(capture.currentUa.size(), 0);
    QCOMPARE(capture.logic.size(), 0);
    QCOMPARE(capture.meta.nSamples, qint64(0));
}

void TestInfrastructure::finalizeCorruptSpoolKeepsSpoolAndRaises()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->append(captureBatch(0, {1.0F, 2.0F}, QByteArray("\0\1", 2)));
    const QString spool = repository.runDir() + QStringLiteral("/cap_a.ppk2spool");
    QFile file(spool);
    QVERIFY(file.open(QIODevice::Append));
    file.write(QByteArray("\x01\x02", 2));
    file.close();
    bool threw = false;
    try {
        writer->finalize();
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
    QVERIFY(QFileInfo::exists(spool)); // recoverable, not deleted
}

void TestInfrastructure::finalizeExistingNpzKeepsSpoolAndRaises()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->append(captureBatch(0, {1.0F}, QByteArray("\0", 1)));
    const QString npz = repository.runDir() + QStringLiteral("/cap_a.npz");
    QFile file(npz);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("not a real npz");
    file.close();
    bool threw = false;
    try {
        writer->finalize();
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
    QVERIFY(QFileInfo::exists(repository.runDir() + QStringLiteral("/cap_a.ppk2spool")));
    QCOMPARE(readAllBytes(npz), QByteArray("not a real npz"));
}

void TestInfrastructure::appendAndFinalizeAfterFinalizeRaise()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->finalize();
    bool threw = false;
    try {
        writer->append(captureBatch(0, {1.0F}, QByteArray("\0", 1)));
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
    threw = false;
    try {
        writer->finalize();
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestInfrastructure::abortKeepsSpoolAndBlocksFurtherAppends()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->append(captureBatch(0, {1.0F, 2.0F, 3.0F}, QByteArray("\1\1\0", 3)));
    writer->abort();
    const QString spool = repository.runDir() + QStringLiteral("/cap_a.ppk2spool");
    QVERIFY(QFileInfo::exists(spool));
    bool threw = false;
    try {
        writer->append(captureBatch(3, {1.0F}, QByteArray("\0", 1)));
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
    writer->abort(); // idempotent
    QCOMPARE(readAllBytes(spool).size(), 15);
}

void TestInfrastructure::abortAfterFinalizeRaises()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->finalize();
    bool threw = false;
    try {
        writer->abort();
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestInfrastructure::invalidCaptureIdsRejected()
{
    const QStringList bad = {QString(), QStringLiteral("../evil"), QStringLiteral("a/b"),
                             QStringLiteral(".hidden"), QStringLiteral("x..y"),
                             QStringLiteral("a b")};
    for (const QString &id : bad) {
        bool threw = false;
        try {
            validateCaptureId(id);
        } catch (const CaptureError &) {
            threw = true;
        }
        QVERIFY2(threw, qPrintable(QStringLiteral("id should be rejected: %1").arg(id)));
    }
    for (const QString &id : {QStringLiteral("cap_a"), QStringLiteral("A-b._9"),
                              QStringLiteral("run_20261208_1")}) {
        validateCaptureId(id); // must not throw
    }
}

void TestInfrastructure::startRefusesExistingSpool()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto first = repository.start(makeMeta());
    first->append(captureBatch(0, {1.0F}, QByteArray("\0", 1)));
    first->abort();
    bool threw = false;
    try {
        repository.start(makeMeta());
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestInfrastructure::startRefusesExistingNpz()
{
    QTemporaryDir temp;
    NpzCaptureRepository repository(temp.path() + QStringLiteral("/sessions"));
    auto writer = repository.start(makeMeta());
    writer->finalize();
    bool threw = false;
    try {
        repository.start(makeMeta());
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestInfrastructure::readCaptureRejectsMissingFile()
{
    bool threw = false;
    try {
        readNpzCapture(QStringLiteral("/nonexistent/ppk2.npz"));
    } catch (const CaptureError &) {
        threw = true;
    }
    QVERIFY(threw);
}

int runTestInfrastructure(int argc, char **argv)
{
    TestInfrastructure test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_infrastructure.moc"
