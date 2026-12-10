#include "support.h"
#include "tools/ppk2/application/pipeline.h"
#include "tools/ppk2/application/service.h"
#include "tools/ppk2/application/stats.h"
#include "tools/ppk2/domain/converter.h"
#include "tools/ppk2/infrastructure/fake_capture.h"
#include "tools/ppk2/infrastructure/fake_gateway.h"

#include <QRegularExpression>
#include <QtTest>

#include <cmath>
#include <limits>
#include <memory>

using egt::ppk2::application::SampleBatch;
using egt::ppk2::application::SamplePipeline;
using egt::ppk2::application::RunningStats;
using egt::ppk2::domain::CalibrationTable;
using egt::ppk2::domain::MeasurementMode;
using egt::ppk2::domain::PowerStats;
using egt::ppk2::domain::SampleWord;
using egt::ppk2::infrastructure::encodeStream;
using egt::ppk2::infrastructure::FakeCaptureRepository;
using egt::ppk2::infrastructure::FakeProbeGateway;
using egt::ppk2::infrastructure::Gate;
using egt::ppk2::test::kTestPort;
using egt::ppk2::test::makeBatch;
using egt::ppk2::test::RecordingProbeListener;
using egt::ppk2::test::waitUntil;

class TestApplication : public QObject {
    Q_OBJECT
private slots:
    // pipeline
    void pipelineCounterContinuity();
    void pipelineKeepsPartialWord();
    void pipelineCounterGapInsertsNan();
    void pipelineGapOf63AndWrap();
    void pipelineFirstWordIsNeverAGap();
    void pipelineRangeSwitchMatchesDirectConversion();
    void pipelineSetVddMidStreamKeepsFilterState();
    void pipelineResetRestoresConstructorState();

    // stats
    void statsInitialIsAllZero();
    void statsCountsNanInNAndDuration();
    void statsMeanMinMaxIgnoreNan();
    void statsNanOnlyIsTotalLossWithoutMean();
    void statsLostFractionIsMissedOverN();
    void statsChargeAndEnergyFormulas();
    void statsInfinityIsIgnoredLikeNan();
    void statsSetVddAndReset();
    void statsMeasuredRate();

    // service: connection
    void connectPublishesConnectingThenConnected();
    void connectFailureAllowsRetry();
    void connectWhileConnectedIsRejected();
    void connectAfterShutdownRaises();
    void shutdownIsIdempotent();
    void disconnectIsIdempotentAndClosesTheGateway();

    // service: safety guards
    void configurationRequiresConnection();
    void dutPowerOnRequiresConfirmation();
    void dutPowerOnWithConfirmationReachesTheDevice();
    void dutPowerOffNeedsNoConfirmation();
    void sourceVoltageWhilePoweredRequiresConfirmation();
    void sourceVoltageWithConfirmationAndClamping();
    void resistorRangeValidatesTheDomain();
    void setVddIsSoftwareOnly();
    void setModeReachesTheDeviceAndSnapshot();

    // service: measurement lifecycle
    void startRequiresConnectionAndMode();
    void sourceModeRequiresAVoltageBeforeStarting();
    void startWithoutRepositoryRaisesCaptureError();
    void startAndStopProduceFullCaptureMeta();
    void stopRequiresStreaming();
    void statsEventsAreDeliveredWhileMeasuring();
    void disconnectWhileStreamingFinalises();
    void shutdownWhileMeasuringFinalisesAndCloses();
    void shutdownKeepsSayingTheSupplyMayPersist();
    void shutdownWaitsForALongCapture();
    void shutdownGivesUpHonestlyOnACaptureThatNeverFinishes();
    void shutdownDoesNotHangOnAWorkerParkedInOpen();

    // service: failures
    void captureAppendFailureStopsCaptureButNotTheMeasurement();
    void captureMetadataFailureIsNotFinalised();
    void readFailureGoesToError();
    void listenerExceptionsAreIsolated();
    void startFailureWhenCaptureCannotBeCreated();
    void commandFailureIsADeviceError();

    // service: discovery
    void listDevicesWorksWhileConnected();
    void listDevicesIsRefusedWhileMeasuring();
    void listDevicesRunsOnTheWorkerThread();
    void discoveryErrorsArePropagated();

    // service: supply knowledge
    void disconnectingWhilePoweredSaysTheSupplyMayPersist();
    void disconnectingWhileUnpoweredRaisesNoDoubt();
    void doubtSurvivesReconnectUntilAPowerCommandIsTaken();
    void powerOffQueuedAheadOfDisconnectIsSentFirst();
    void failedPowerOffBeforeDisconnectIsReported();
    void failedPowerOffWhileConnectedNamesTheRisk();
    void losingTheProbeWhilePoweredKeepsTheDoubt();
    void freshServiceClaimsNothing();
};

namespace {

struct Env {
    egt::ppk2::application::ManualClock clock;
    FakeProbeGateway *gateway = nullptr;
    FakeCaptureRepository *repo = nullptr;
    std::unique_ptr<egt::ppk2::application::Ppk2Service> service;
    std::shared_ptr<RecordingProbeListener> listener;

    ~Env()
    {
        if (service) {
            service->shutdown(2.0, 2.0);
        }
    }
};

std::unique_ptr<Env> makeEnv(bool capture = true, bool failOnCreate = false,
                             const QString &failOn = {}, double statsInterval = 0.05)
{
    auto env = std::make_unique<Env>();
    auto gateway = std::make_unique<FakeProbeGateway>(&env->clock);
    env->gateway = gateway.get();
    std::unique_ptr<FakeCaptureRepository> repo;
    if (capture) {
        repo = std::make_unique<FakeCaptureRepository>(failOnCreate, failOn);
        env->repo = repo.get();
    }
    env->listener = std::make_shared<RecordingProbeListener>();
    env->service = std::make_unique<egt::ppk2::application::Ppk2Service>(
        std::move(gateway), std::move(repo), &env->clock, statsInterval);
    env->service->subscribe(env->listener);
    return env;
}

bool connectAndWait(Env &env)
{
    env.service->connectPort(kTestPort);
    return env.listener->waitForState(egt::ppk2::application::ProbeState::Connected);
}

bool waitCommand(Env &env, const QString &name, int timeoutMs = 2000)
{
    return waitUntil([&env, name] { return env.gateway->commandsOf(name).size() > 0; },
                     timeoutMs);
}

bool scriptAndWait(Env &env, const QByteArray &data, qint64 total)
{
    env.gateway->scriptStream(data);
    return waitUntil([&env, total] {
        return env.service->snapshot().stats.nSamples >= total;
    });
}

bool startMeasuring(Env &env, MeasurementMode mode = MeasurementMode::Ampere)
{
    env.service->setMode(mode);
    if (!waitUntil([&env, mode] { return env.service->snapshot().mode == mode; })) {
        return false;
    }
    if (mode == MeasurementMode::Source) {
        env.service->setSourceVoltage(3000, false);
    }
    env.service->startMeasurement();
    return env.listener->waitForState(egt::ppk2::application::ProbeState::Streaming);
}

void assertCurrentsClose(const QVector<float> &actual, const QVector<double> &expected)
{
    QCOMPARE(actual.size(), expected.size());
    for (int i = 0; i < actual.size(); ++i) {
        const double a = actual.at(i);
        const double b = expected.at(i);
        if (std::isnan(a) || std::isnan(b)) {
            QVERIFY(std::isnan(a) && std::isnan(b));
            continue;
        }
        QVERIFY2(std::abs(a - b) <= std::abs(b) * 1e-5 + 1e-9,
                 qPrintable(QStringLiteral("sample %1: %2 vs %3").arg(i).arg(a).arg(b)));
    }
}

QVector<SampleWord> wordsOf(const QByteArray &data)
{
    QVector<SampleWord> words;
    for (int i = 0; i + 4 <= data.size(); i += 4) {
        const auto *bytes = reinterpret_cast<const uchar *>(data.constData() + i);
        const quint32 raw = static_cast<quint32>(bytes[0])
            | (static_cast<quint32>(bytes[1]) << 8)
            | (static_cast<quint32>(bytes[2]) << 16)
            | (static_cast<quint32>(bytes[3]) << 24);
        words.append(SampleWord::fromUint32(raw));
    }
    return words;
}

QVector<double> directConvert(const QByteArray &data, int vddMv = 3300)
{
    egt::ppk2::domain::SampleConverter converter(CalibrationTable(), vddMv);
    QVector<double> out;
    for (const SampleWord &word : wordsOf(data)) {
        out.append(converter.convert(word));
    }
    return out;
}

} // namespace

// ---- pipeline --------------------------------------------------------------------

void TestApplication::pipelineCounterContinuity()
{
    const QByteArray data = encodeStream({0, 1, 2, 3, 4}, 3);
    SamplePipeline pipeline(CalibrationTable(), 3300);
    const SampleBatch batch = pipeline.feed(data, 1000);
    QCOMPARE(batch.size(), 5);
    QCOMPARE(batch.missed, 0);
    QCOMPARE(batch.startIndex, qint64(0));
    QCOMPARE(batch.logic, QByteArray(5, '\0'));
    QCOMPARE(batch.timestampNs, qint64(1000));
    QVector<float> currents = batch.currentUa;
    assertCurrentsClose(currents, directConvert(data));
    QCOMPARE(pipeline.startIndex(), qint64(5));
}

void TestApplication::pipelineKeepsPartialWord()
{
    const QByteArray data = encodeStream({10, 11});
    SamplePipeline pipeline(CalibrationTable(), 3300);
    QCOMPARE(pipeline.feed(data.left(2), 0).size(), 0);
    QCOMPARE(pipeline.pendingBytes(), 2);
    const SampleBatch batch = pipeline.feed(data.mid(2), 1);
    QCOMPARE(batch.size(), 2);
    QCOMPARE(pipeline.pendingBytes(), 0);
    assertCurrentsClose(batch.currentUa, directConvert(data));
}

void TestApplication::pipelineCounterGapInsertsNan()
{
    const QByteArray data = encodeStream({100, 200}, 0, {}, {}, {5, 10});
    SamplePipeline pipeline(CalibrationTable(), 3300);
    const SampleBatch batch = pipeline.feed(data, 0);
    QCOMPARE(batch.size(), 6);
    QCOMPARE(batch.missed, 4);
    QVERIFY(!std::isnan(batch.currentUa.at(0)));
    for (int i = 1; i < 5; ++i) {
        QVERIFY(std::isnan(batch.currentUa.at(i)));
    }
    QVERIFY(!std::isnan(batch.currentUa.at(5)));
    QCOMPARE(batch.logic, QByteArray(6, '\0'));
}

void TestApplication::pipelineGapOf63AndWrap()
{
    const QByteArray same = encodeStream({100, 200}, 0, {}, {}, {7, 7});
    SamplePipeline pipeline(CalibrationTable(), 3300);
    SampleBatch batch = pipeline.feed(same, 0);
    QCOMPARE(batch.size(), 65);
    QCOMPARE(batch.missed, 63);

    const QByteArray wrap = encodeStream({100, 200, 300}, 0, {}, {}, {62, 63, 0});
    SamplePipeline clean(CalibrationTable(), 3300);
    QCOMPARE(clean.feed(wrap, 0).missed, 0);

    const QByteArray wrapGap = encodeStream({100, 200}, 0, {}, {}, {62, 1});
    SamplePipeline gap(CalibrationTable(), 3300);
    batch = gap.feed(wrapGap, 0);
    QCOMPARE(batch.size(), 4);
    QCOMPARE(batch.missed, 2);
}

void TestApplication::pipelineFirstWordIsNeverAGap()
{
    const QByteArray data = encodeStream({100}, 17);
    SamplePipeline pipeline(CalibrationTable(), 3300);
    const SampleBatch batch = pipeline.feed(data, 0);
    QCOMPARE(batch.size(), 1);
    QCOMPARE(batch.missed, 0);
}

void TestApplication::pipelineRangeSwitchMatchesDirectConversion()
{
    const QByteArray data = encodeStream({200, 201, 202, 203, 204, 205, 206, 207}, 0,
                                         {0, 0, 0, 1, 1, 4, 4, 4});
    SamplePipeline pipeline(CalibrationTable(), 3300);
    const SampleBatch batch = pipeline.feed(data, 0);
    assertCurrentsClose(batch.currentUa, directConvert(data));
}

void TestApplication::pipelineSetVddMidStreamKeepsFilterState()
{
    const QByteArray first = encodeStream({0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
    const QByteArray second = encodeStream({10, 11, 12, 13, 14}, 10);
    SamplePipeline pipeline(CalibrationTable(), 3300);
    const SampleBatch a = pipeline.feed(first, 0);
    pipeline.setVddMv(4500);
    const SampleBatch b = pipeline.feed(second, 1);

    egt::ppk2::domain::SampleConverter converter(CalibrationTable(), 3300);
    QVector<double> reference;
    for (const SampleWord &word : wordsOf(first)) {
        reference.append(converter.convert(word));
    }
    converter.updateVdd(4500);
    for (const SampleWord &word : wordsOf(second)) {
        reference.append(converter.convert(word));
    }
    QVector<float> merged = a.currentUa;
    merged += b.currentUa;
    assertCurrentsClose(merged, reference);
}

void TestApplication::pipelineResetRestoresConstructorState()
{
    SamplePipeline pipeline(CalibrationTable(), 3300, 50);
    pipeline.feed(encodeStream({0, 1, 2, 3, 4}), 0);
    pipeline.feed(QByteArray("\x01\x02", 2), 1);
    pipeline.reset();
    QCOMPARE(pipeline.pendingBytes(), 0);
    QCOMPARE(pipeline.startIndex(), qint64(50));
    const QByteArray data = encodeStream({42}, 9);
    const SampleBatch batch = pipeline.feed(data, 2);
    QCOMPARE(batch.size(), 1);
    QCOMPARE(batch.missed, 0);
    QCOMPARE(batch.startIndex, qint64(50));
    assertCurrentsClose(batch.currentUa, directConvert(data));
}

// ---- stats -----------------------------------------------------------------------

void TestApplication::statsInitialIsAllZero()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock);
    const PowerStats snapshot = stats.snapshot();
    QCOMPARE(snapshot.nSamples, qint64(0));
    QCOMPARE(snapshot.meanUa, 0.0);
    QVERIFY(!snapshot.minUa.has_value());
    QVERIFY(!snapshot.maxUa.has_value());
    QCOMPARE(snapshot.missedRatio(), 0.0);
}

void TestApplication::statsCountsNanInNAndDuration()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock);
    stats.add(makeBatch(0, {1.0F, std::numeric_limits<float>::quiet_NaN(), 3.0F}));
    const PowerStats snapshot = stats.snapshot();
    QCOMPARE(snapshot.nSamples, qint64(3));
    QVERIFY(std::abs(snapshot.durationS - 3.0 / 100000.0) < 1e-12);
    QCOMPARE(snapshot.missedSamples, qint64(0));
}

void TestApplication::statsMeanMinMaxIgnoreNan()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock);
    stats.add(makeBatch(0, {10.0F, std::numeric_limits<float>::quiet_NaN(), 30.0F}));
    stats.add(makeBatch(3, {std::numeric_limits<float>::quiet_NaN(), 20.0F}));
    const PowerStats snapshot = stats.snapshot();
    QVERIFY(std::abs(snapshot.meanUa - 20.0) < 1e-9);
    QCOMPARE(snapshot.minUa.value_or(-1), 10.0);
    QCOMPARE(snapshot.maxUa.value_or(-1), 30.0);
}

void TestApplication::statsNanOnlyIsTotalLossWithoutMean()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock);
    stats.add(makeBatch(0, {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::quiet_NaN()}, {}, 2));
    const PowerStats snapshot = stats.snapshot();
    QCOMPARE(snapshot.nSamples, qint64(2));
    QVERIFY(std::isnan(snapshot.meanUa));
    QVERIFY(!snapshot.minUa.has_value());
    QVERIFY(!snapshot.maxUa.has_value());
    QCOMPARE(snapshot.missedSamples, qint64(2));
    QVERIFY(std::abs(snapshot.missedRatio() - 1.0) < 1e-12);
}

void TestApplication::statsLostFractionIsMissedOverN()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock);
    QVector<float> values;
    for (int i = 0; i < 98; ++i) {
        values.append(1.0F);
    }
    values.append(std::numeric_limits<float>::quiet_NaN());
    values.append(std::numeric_limits<float>::quiet_NaN());
    stats.add(makeBatch(0, values, {}, 2));
    QVERIFY(std::abs(stats.snapshot().missedRatio() - 0.02) < 1e-12);
}

void TestApplication::statsChargeAndEnergyFormulas()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock, 3300);
    stats.add(makeBatch(0, {1000.0F, 2000.0F}));
    const PowerStats snapshot = stats.snapshot();
    QVERIFY(std::abs(snapshot.chargeUc - 3000.0 * 1e-5) < 1e-9);
    QVERIFY(std::abs(snapshot.energyUj - 3000.0 * 3.3 * 1e-5) < 1e-9);
}

void TestApplication::statsInfinityIsIgnoredLikeNan()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock);
    stats.add(makeBatch(0, {std::numeric_limits<float>::infinity(), 5.0F}));
    const PowerStats snapshot = stats.snapshot();
    QVERIFY(std::abs(snapshot.meanUa - 5.0) < 1e-9);
    QVERIFY(std::abs(snapshot.chargeUc - 5.0 * 1e-5) < 1e-12);
    QCOMPARE(snapshot.maxUa.value_or(-1), 5.0);
}

void TestApplication::statsSetVddAndReset()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock, 1000);
    stats.add(makeBatch(0, {1000.0F}));
    stats.setVddMv(2000);
    stats.add(makeBatch(1, {1000.0F}));
    const PowerStats snapshot = stats.snapshot();
    QVERIFY(std::abs(snapshot.energyUj - (1000.0 * 1.0 + 1000.0 * 2.0) * 1e-5) < 1e-9);
    QVERIFY(std::abs(snapshot.chargeUc - 2000.0 * 1e-5) < 1e-9);

    stats.reset();
    QCOMPARE(stats.snapshot().nSamples, qint64(0));
    stats.add(makeBatch(0, {1000.0F}));
    QVERIFY(std::abs(stats.snapshot().energyUj - 1000.0 * 2.0 * 1e-5) < 1e-9);
}

void TestApplication::statsMeasuredRate()
{
    egt::ppk2::application::ManualClock clock;
    RunningStats stats(&clock);
    QVector<float> values;
    for (int i = 0; i < 100; ++i) {
        values.append(static_cast<float>(i));
    }
    stats.add(makeBatch(0, values));
    clock.advance(1'000'000'000);
    stats.add(makeBatch(100, values));
    QVERIFY(std::abs(stats.snapshot().measuredRateHz - 200.0) < 1e-6);

    egt::ppk2::application::ManualClock idle;
    RunningStats noAdvance(&idle);
    noAdvance.add(makeBatch(0, {1.0F}));
    QCOMPARE(noAdvance.snapshot().measuredRateHz, 0.0);
}

// ---- service: connection ----------------------------------------------------------

void TestApplication::connectPublishesConnectingThenConnected()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    const auto states = env->listener->states();
    QVERIFY(!states.isEmpty());
    QVERIFY((states.first()) == egt::ppk2::application::ProbeState::Connecting);
    QVERIFY(states.contains(egt::ppk2::application::ProbeState::Connected));
    const auto snapshot = env->service->snapshot();
    QVERIFY((snapshot.state) == egt::ppk2::application::ProbeState::Connected);
    QCOMPARE(snapshot.port.value_or(QString()), kTestPort);
    QVERIFY(snapshot.identity.has_value());
    QCOMPARE(snapshot.identity->hwCode.value_or(0), 45299);
    QCOMPARE(snapshot.isCalibrated().value_or(true), false);
    QCOMPARE(env->gateway->commandNames().first(), QStringLiteral("open"));
    QCOMPARE(env->gateway->commandsOf(QStringLiteral("open")).first().toString(), kTestPort);
}

void TestApplication::connectFailureAllowsRetry()
{
    auto env = makeEnv();
    env->gateway->openError = egt::ppk2::application::GatewayError(
        egt::ppk2::application::GatewayErrorKind::OpenFailed, QStringLiteral("端口被占用"));
    env->service->connectPort(kTestPort);
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Error));
    auto snapshot = env->service->snapshot();
    QVERIFY((snapshot.state) == egt::ppk2::application::ProbeState::Error);
    QVERIFY(snapshot.error.has_value());
    QCOMPARE(snapshot.error->kind, QStringLiteral("open_failed"));
    QVERIFY(snapshot.error->message.contains(QStringLiteral("端口被占用")));

    env->gateway->openError.reset();
    env->service->connectPort(kTestPort);
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Connected));
}

void TestApplication::connectWhileConnectedIsRejected()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    bool threw = false;
    try {
        env->service->connectPort(kTestPort);
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestApplication::connectAfterShutdownRaises()
{
    auto env = makeEnv();
    env->service->shutdown(2.0);
    bool threw = false;
    try {
        env->service->connectPort(kTestPort);
    } catch (const std::runtime_error &error) {
        threw = QString::fromUtf8(error.what()).contains(QStringLiteral("服务已关闭"));
    }
    QVERIFY(threw);
}

void TestApplication::shutdownIsIdempotent()
{
    auto env = makeEnv();
    env->service->shutdown(2.0);
    env->service->shutdown(2.0);
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Disconnected);
}

void TestApplication::disconnectIsIdempotentAndClosesTheGateway()
{
    auto env = makeEnv();
    env->service->disconnectProbe();
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Disconnected);
    QVERIFY(connectAndWait(*env));
    env->service->disconnectProbe();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Disconnected));
    QVERIFY(waitUntil([&env] { return env->gateway->closeCalls >= 1; }));
    const auto snapshot = env->service->snapshot();
    QVERIFY(!snapshot.port.has_value());
    QVERIFY(!snapshot.identity.has_value());
    QVERIFY(!snapshot.dutPower);
}

// ---- safety guards -----------------------------------------------------------------

void TestApplication::configurationRequiresConnection()
{
    auto env = makeEnv();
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
    expectInvalid([&] { env->service->setMode(MeasurementMode::Ampere); });
    expectInvalid([&] { env->service->setSourceVoltage(3300, true); });
    expectInvalid([&] { env->service->setDutPower(true, true); });
    expectInvalid([&] { env->service->setResistorRange(2); });
    expectInvalid([&] { env->service->setSpikeFiltering(false); });
    expectInvalid([&] { env->service->setVdd(3300); });
    QCOMPARE(env->gateway->commandCount(), 0);
}

void TestApplication::dutPowerOnRequiresConfirmation()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    bool threw = false;
    try {
        env->service->setDutPower(true);
    } catch (const egt::ppk2::domain::ConfirmationRequired &) {
        threw = true;
    }
    QVERIFY(threw);
    QVERIFY(env->gateway->commandsOf(QStringLiteral("set_dut_power")).isEmpty());
    QVERIFY(!env->service->snapshot().dutPower);
}

void TestApplication::dutPowerOnWithConfirmationReachesTheDevice()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    QCOMPARE(env->gateway->commandsOf(QStringLiteral("set_dut_power")).first().toBool(), true);
    QVERIFY(env->service->snapshot().dutPower);
}

void TestApplication::dutPowerOffNeedsNoConfirmation()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    env->service->setDutPower(false);
    QVERIFY(waitUntil([&env] {
        return env->gateway->commandsOf(QStringLiteral("set_dut_power")).size() >= 2;
    }));
    const auto sent = env->gateway->commandsOf(QStringLiteral("set_dut_power"));
    QCOMPARE(sent.at(0).toBool(), true);
    QCOMPARE(sent.at(1).toBool(), false);
    QVERIFY(!env->service->snapshot().dutPower);
}

void TestApplication::sourceVoltageWhilePoweredRequiresConfirmation()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    bool threw = false;
    try {
        env->service->setSourceVoltage(3300);
    } catch (const egt::ppk2::domain::ConfirmationRequired &) {
        threw = true;
    }
    QVERIFY(threw);
    QVERIFY(env->gateway->commandsOf(QStringLiteral("set_source_voltage")).isEmpty());
}

void TestApplication::sourceVoltageWithConfirmationAndClamping()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->service->setSourceVoltage(9999, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_source_voltage")));
    QCOMPARE(env->gateway->commandsOf(QStringLiteral("set_source_voltage")).first().toInt(),
             5000);
    const auto snapshot = env->service->snapshot();
    QCOMPARE(snapshot.sourceMv.value_or(0), 5000);
    QCOMPARE(snapshot.vddMv, 5000);
}

void TestApplication::resistorRangeValidatesTheDomain()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    bool threw = false;
    try {
        env->service->setResistorRange(5);
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    QVERIFY(threw);
    env->service->setResistorRange(2);
    QVERIFY(waitCommand(*env, QStringLiteral("set_resistor_range")));
    QCOMPARE(env->service->snapshot().resistorRange.value_or(-1), 2);
}

void TestApplication::setVddIsSoftwareOnly()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setVdd(2700);
    QVERIFY(env->gateway->commandsOf(QStringLiteral("set_vdd")).isEmpty());
    QCOMPARE(env->service->snapshot().vddMv, 2700);
}

void TestApplication::setModeReachesTheDeviceAndSnapshot()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setMode(MeasurementMode::Source);
    QVERIFY(waitCommand(*env, QStringLiteral("set_mode")));
    QCOMPARE(env->gateway->commandsOf(QStringLiteral("set_mode")).first().toInt(),
             static_cast<int>(MeasurementMode::Source));
    QVERIFY(env->service->snapshot().mode.value_or(MeasurementMode::Ampere)
             == MeasurementMode::Source);
}

// ---- measurement lifecycle --------------------------------------------------------

void TestApplication::startRequiresConnectionAndMode()
{
    auto env = makeEnv();
    bool threw = false;
    try {
        env->service->startMeasurement();
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
    QVERIFY(connectAndWait(*env));
    threw = false;
    try {
        env->service->startMeasurement();
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestApplication::sourceModeRequiresAVoltageBeforeStarting()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setMode(MeasurementMode::Source);
    QVERIFY(waitUntil([&env] {
        return env->service->snapshot().mode == MeasurementMode::Source;
    }));
    bool threw = false;
    try {
        env->service->startMeasurement();
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
    env->service->setSourceVoltage(3300, true);
    env->gateway->scriptStream(encodeStream({0, 1, 2}));
    env->service->startMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Streaming));
    QVERIFY(env->service->snapshot().mode.value_or(MeasurementMode::Ampere)
             == MeasurementMode::Source);
}

void TestApplication::startWithoutRepositoryRaisesCaptureError()
{
    auto env = makeEnv(false);
    QVERIFY(connectAndWait(*env));
    env->service->setMode(MeasurementMode::Ampere);
    QVERIFY(waitUntil([&env] {
        return env->service->snapshot().mode == MeasurementMode::Ampere;
    }));
    bool threw = false;
    try {
        env->service->startMeasurement();
    } catch (const egt::ppk2::application::CaptureError &error) {
        threw = error.message().contains(QStringLiteral("落盘不可用"));
    }
    QVERIFY(threw);
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Connected);
}

void TestApplication::startAndStopProduceFullCaptureMeta()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setMode(MeasurementMode::Ampere);
    QVERIFY(waitUntil([&env] {
        return env->service->snapshot().mode == MeasurementMode::Ampere;
    }));
    env->service->setVdd(3300);
    QVERIFY(waitUntil([&env] { return env->service->snapshot().vddMv == 3300; }));

    QByteArray data;
    for (int i = 0; i < 3; ++i) {
        data += encodeStream([&] {
            QVector<int> values;
            for (int n = 0; n < 40; ++n) {
                values.append(40 * i + n);
            }
            return values;
        }(), 40 * i);
    }
    env->gateway->scriptStream(data);
    env->service->startMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Streaming));
    QCOMPARE(env->gateway->startStreamCalls, qint64(1));
    QVERIFY(waitUntil([&env] { return env->service->snapshot().stats.nSamples == 120; }));
    auto snapshot = env->service->snapshot();
    QVERIFY(snapshot.captureActive);
    QVERIFY(snapshot.captureId.has_value());
    const QRegularExpression idPattern(QStringLiteral("^cap_\\d{8}_\\d{6}_[0-9a-f]{6}$"));
    QVERIFY(idPattern.match(*snapshot.captureId).hasMatch());
    QVERIFY(!snapshot.capturePath.has_value());

    env->service->stopMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Connected));
    QCOMPARE(env->gateway->stopStreamCalls, qint64(1));
    const auto record = env->repo->lastRecord();
    QVERIFY(record != nullptr);
    QCOMPARE(record->finalizeCalls, 1);
    QCOMPARE(record->abortCalls, 0);
    QVERIFY(record->hasFinalizedMeta);
    const auto &meta = record->finalizedMeta;
    QVERIFY(idPattern.match(meta.captureId).hasMatch());
    QCOMPARE(meta.mode, QStringLiteral("AMPERE"));
    QCOMPARE(meta.vddMv, 3300);
    QCOMPARE(meta.calibrated, false);
    QCOMPARE(meta.hwCode.value_or(0), 45299);
    QCOMPARE(meta.nSamples, qint64(120));
    QCOMPARE(meta.missedSamples, qint64(0));
    QVERIFY(std::abs(meta.durationS - 120.0 / 100000.0) < 1e-6);
    QVERIFY(meta.sampleRate > 0.0 && meta.sampleRate <= 100000.1);
    QVERIFY(meta.startedAt > 0.0);

    snapshot = env->service->snapshot();
    QVERIFY((snapshot.state) == egt::ppk2::application::ProbeState::Connected);
    QCOMPARE(snapshot.capturePath.value_or(QString()), record->finalizedPath);
    QVERIFY(!snapshot.captureActive);
    QCOMPARE(snapshot.stats.nSamples, qint64(120));
    QCOMPARE(snapshot.stats.missedSamples, qint64(0));
}

void TestApplication::stopRequiresStreaming()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    bool threw = false;
    try {
        env->service->stopMeasurement();
    } catch (const egt::ppk2::domain::InvalidSessionState &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestApplication::statsEventsAreDeliveredWhileMeasuring()
{
    auto env = makeEnv(true, false, {}, 0.05);
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream([] {
        QVector<int> values;
        for (int i = 0; i < 200; ++i) {
            values.append(i);
        }
        return values;
    }()), 200));
    QVERIFY(waitUntil([&env] { return !env->listener->stats().isEmpty(); }));
    const auto stats = env->listener->stats().last().stats;
    QVERIFY(stats.nSamples >= 200);
    env->service->stopMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Connected));
}

void TestApplication::disconnectWhileStreamingFinalises()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream([] {
        QVector<int> values;
        for (int i = 0; i < 30; ++i) {
            values.append(i);
        }
        return values;
    }()), 30));
    env->service->disconnectProbe();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Disconnected));
    const auto record = env->repo->lastRecord();
    QVERIFY(record != nullptr);
    QVERIFY(waitUntil([&record] { return record->finalizeCalls == 1; }));
    QVERIFY(waitUntil([&env] { return env->gateway->closeCalls >= 1; }));
    QCOMPARE(env->gateway->stopStreamCalls, qint64(1));
    QVERIFY(!env->service->snapshot().captureActive);
}

void TestApplication::shutdownWhileMeasuringFinalisesAndCloses()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream({100, 101, 102, 103}), 4));
    env->service->shutdown(2.0);
    const auto record = env->repo->lastRecord();
    QVERIFY(record != nullptr);
    QCOMPARE(record->finalizeCalls, 1);
    QCOMPARE(record->abortCalls, 0);
    QCOMPARE(env->gateway->stopStreamCalls, qint64(1));
    QCOMPARE(env->gateway->closeCalls, qint64(1));
    QVERIFY(!env->gateway->isConnected());
    const auto snapshot = env->service->snapshot();
    QVERIFY((snapshot.state) == egt::ppk2::application::ProbeState::Disconnected);
    QVERIFY(!snapshot.captureActive);
    QVERIFY(!snapshot.port.has_value());
    QVERIFY(!snapshot.identity.has_value());
    QCOMPARE(snapshot.stats.nSamples, qint64(4));
    QCOMPARE(snapshot.capturePath.value_or(QString()), record->finalizedPath);
    QVERIFY((env->listener->states().last()) == egt::ppk2::application::ProbeState::Disconnected);
}

void TestApplication::shutdownKeepsSayingTheSupplyMayPersist()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->service->shutdown(2.0);
    const auto snapshot = env->service->snapshot();
    QVERIFY((snapshot.state) == egt::ppk2::application::ProbeState::Disconnected);
    QVERIFY(!snapshot.dutPower);
    QVERIFY(snapshot.dutPowerMayPersist);
}

void TestApplication::shutdownWaitsForALongCapture()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream({100, 101, 102, 103}), 4));
    const auto record = env->repo->lastRecord();
    QVERIFY(record != nullptr);
    record->finalizeGate = std::make_shared<Gate>();
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread quitting([&env, done] {
        env->service->shutdown(0.2);
        done->store(true);
    });
    QVERIFY(waitUntil([&record] { return record->finalizeCalls == 1; }));
    QThread::msleep(600);
    QVERIFY(!done->load()); // well past the 0.2 s timeout: the npz write is awaited
    record->finalizeGate->set();
    quitting.join();
    QVERIFY(done->load());
    QCOMPARE(env->service->snapshot().capturePath.value_or(QString()),
             record->finalizedPath);
}

void TestApplication::shutdownGivesUpHonestlyOnACaptureThatNeverFinishes()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream({100, 101, 102, 103}), 4));
    const auto record = env->repo->lastRecord();
    QVERIFY(record != nullptr);
    record->finalizeGate = std::make_shared<Gate>();
    env->service->shutdown(0.2, 0.2);
    const auto stuck = env->service->snapshot();
    QVERIFY(!stuck.capturePath.has_value());
    QVERIFY(stuck.captureActive);
    record->finalizeGate->set();
    env->service->shutdown(2.0, 2.0); // the queued close still runs once the gate opens
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Disconnected);
}

void TestApplication::shutdownDoesNotHangOnAWorkerParkedInOpen()
{
    auto env = makeEnv();
    env->gateway->openGate = std::make_shared<Gate>();
    env->service->connectPort(kTestPort);
    QVERIFY(waitUntil([&env] { return env->gateway->openCalls >= 1; }));
    QElapsedTimer timer;
    timer.start();
    env->service->shutdown(0.2);
    QVERIFY(timer.elapsed() < 2000);
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Connecting); // not faked as closed
    env->gateway->openGate->set();
    QVERIFY(waitUntil([&env] {
        return env->service->snapshot().state
            == egt::ppk2::application::ProbeState::Disconnected;
    }));
    QVERIFY(!env->gateway->isConnected());
}

// ---- failures ---------------------------------------------------------------------

void TestApplication::captureAppendFailureStopsCaptureButNotTheMeasurement()
{
    auto env = makeEnv(true, false, QStringLiteral("append"));
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream([] {
        QVector<int> values;
        for (int i = 0; i < 20; ++i) {
            values.append(i);
        }
        return values;
    }()), 20));
    QVERIFY(waitUntil([&env] {
        return env->service->snapshot().error.has_value()
            && env->service->snapshot().error->kind == QStringLiteral("capture_failed");
    }));
    auto record = env->repo->lastRecord();
    QVERIFY(record != nullptr);
    QVERIFY(record->aborted);

    env->gateway->scriptStream(encodeStream([] {
        QVector<int> values;
        for (int i = 100; i < 140; ++i) {
            values.append(i);
        }
        return values;
    }(), 20));
    QVERIFY(waitUntil([&env] { return env->service->snapshot().stats.nSamples == 60; }));
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Streaming);
    QVERIFY(env->listener->batches().size() >= 2);

    env->service->stopMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Connected));
    QCOMPARE(record->finalizeCalls, 0);
    QVERIFY(!env->service->snapshot().capturePath.has_value());
}

void TestApplication::captureMetadataFailureIsNotFinalised()
{
    auto env = makeEnv(true, false, QStringLiteral("update_meta"));
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream([] {
        QVector<int> values;
        for (int i = 0; i < 20; ++i) {
            values.append(i);
        }
        return values;
    }()), 20));
    env->service->stopMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Connected));
    const auto record = env->repo->lastRecord();
    QVERIFY(record != nullptr);
    QCOMPARE(record->finalizeCalls, 0); // no npz carrying known-wrong metadata
    QCOMPARE(record->abortCalls, 1);
    const auto snapshot = env->service->snapshot();
    QVERIFY(!snapshot.capturePath.has_value());
    QVERIFY(snapshot.error.has_value());
    QCOMPARE(snapshot.error->kind, QStringLiteral("capture_failed"));
    QVERIFY(snapshot.error->message.contains(QStringLiteral("元数据")));
}

void TestApplication::readFailureGoesToError()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream({0, 1, 2, 3, 4, 5, 6, 7, 8, 9}), 10));
    env->gateway->failReadsAfter(
        0, egt::ppk2::application::GatewayError(
               egt::ppk2::application::GatewayErrorKind::DeviceLost,
               QStringLiteral("USB 已拔出")));
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Error));
    const auto snapshot = env->service->snapshot();
    QVERIFY(snapshot.error.has_value());
    QCOMPARE(snapshot.error->kind, QStringLiteral("device_lost"));
    QVERIFY(snapshot.error->message.contains(QStringLiteral("USB 已拔出")));
    QVERIFY(!snapshot.captureActive);
    QVERIFY(!env->gateway->isConnected());
}

void TestApplication::listenerExceptionsAreIsolated()
{
    auto env = makeEnv();
    auto failing = std::make_shared<egt::ppk2::test::FailingProbeListener>();
    env->service->subscribe(failing);
    QVERIFY(connectAndWait(*env));
    QVERIFY(failing->calls.load() >= 1);
    QVERIFY(startMeasuring(*env));
    QVERIFY(scriptAndWait(*env, encodeStream({0, 1, 2, 3, 4, 5, 6, 7, 8, 9}), 10));
    env->service->stopMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Connected));
    QVERIFY(!env->listener->batches().isEmpty());
}

void TestApplication::startFailureWhenCaptureCannotBeCreated()
{
    auto env = makeEnv(true, true);
    QVERIFY(connectAndWait(*env));
    env->service->setMode(MeasurementMode::Ampere);
    QVERIFY(waitUntil([&env] {
        return env->service->snapshot().mode == MeasurementMode::Ampere;
    }));
    env->service->startMeasurement();
    QVERIFY(waitUntil([&env] {
        return env->service->snapshot().error.has_value()
            && env->service->snapshot().error->kind == QStringLiteral("capture_failed");
    }));
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Connected);
    QCOMPARE(env->gateway->startStreamCalls, qint64(0));
}

void TestApplication::commandFailureIsADeviceError()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->gateway->failCommand(
        QStringLiteral("set_mode"),
        egt::ppk2::application::GatewayError(
            egt::ppk2::application::GatewayErrorKind::Io, QStringLiteral("写入失败")));
    env->service->setMode(MeasurementMode::Ampere);
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Error));
    const auto snapshot = env->service->snapshot();
    QVERIFY(snapshot.error.has_value());
    QCOMPARE(snapshot.error->kind, QStringLiteral("io"));
    QVERIFY(!env->gateway->isConnected());
}

// ---- discovery --------------------------------------------------------------------

void TestApplication::listDevicesWorksWhileConnected()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    const auto devices = env->service->listDevices();
    QCOMPARE(devices.size(), 2);
    QCOMPARE(devices.at(0).device, QStringLiteral("/dev/cu.fakeA"));
    QCOMPARE(devices.at(1).device, QStringLiteral("/dev/cu.fakeB"));
    QCOMPARE(env->service->snapshot().state,
             egt::ppk2::application::ProbeState::Connected);
}

void TestApplication::listDevicesIsRefusedWhileMeasuring()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    QVERIFY(startMeasuring(*env));
    bool threw = false;
    try {
        env->service->listDevices();
    } catch (const egt::ppk2::domain::InvalidSessionState &error) {
        threw = error.message().contains(QStringLiteral("测量"));
    }
    QVERIFY(threw);
    QVERIFY(!env->gateway->commandNames().contains(QStringLiteral("discover")));
    env->service->stopMeasurement();
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Connected));
}

void TestApplication::listDevicesRunsOnTheWorkerThread()
{
    auto env = makeEnv();
    env->service->listDevices();
    const auto ids = env->gateway->commandThreads(QStringLiteral("discover"));
    QVERIFY(!ids.isEmpty());
    QVERIFY(!ids.contains(std::this_thread::get_id()));
}

void TestApplication::discoveryErrorsArePropagated()
{
    auto env = makeEnv();
    env->gateway->discoverError = egt::ppk2::application::GatewayError(
        egt::ppk2::application::GatewayErrorKind::Io, QStringLiteral("枚举失败"));
    bool threw = false;
    try {
        env->service->listDevices();
    } catch (const egt::ppk2::application::GatewayError &) {
        threw = true;
    }
    QVERIFY(threw);
}

// ---- supply knowledge -------------------------------------------------------------

void TestApplication::disconnectingWhilePoweredSaysTheSupplyMayPersist()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->service->disconnectProbe();
    const auto snapshot = env->service->snapshot();
    QVERIFY((snapshot.state) == egt::ppk2::application::ProbeState::Disconnected);
    QVERIFY(!snapshot.dutPower);
    QVERIFY(snapshot.dutPowerMayPersist);
}

void TestApplication::disconnectingWhileUnpoweredRaisesNoDoubt()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->disconnectProbe();
    QVERIFY(!env->service->snapshot().dutPowerMayPersist);
}

void TestApplication::doubtSurvivesReconnectUntilAPowerCommandIsTaken()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->service->disconnectProbe();
    QVERIFY(connectAndWait(*env));
    QVERIFY(env->service->snapshot().dutPowerMayPersist);
    env->service->setDutPower(false);
    QVERIFY(waitUntil([&env] {
        return env->gateway->commandsOf(QStringLiteral("set_dut_power")).size() >= 2;
    }));
    QVERIFY(waitUntil([&env] { return !env->service->snapshot().dutPowerMayPersist; }));
    QVERIFY(!env->service->snapshot().dutPower);
}

void TestApplication::powerOffQueuedAheadOfDisconnectIsSentFirst()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->service->setDutPower(false);
    env->service->disconnectProbe();
    QVERIFY(env->service->snapshot().dutPowerMayPersist); // provisional, not yet sent
    QVERIFY(waitUntil([&env] {
        const auto names = env->gateway->commandNames();
        return names.size() >= 2 && names.at(names.size() - 2) == QStringLiteral("set_dut_power")
            && names.last() == QStringLiteral("close");
    }));
    QVERIFY(waitUntil([&env] { return !env->service->snapshot().dutPowerMayPersist; }));
    QVERIFY(!env->service->snapshot().error.has_value());
}

void TestApplication::failedPowerOffBeforeDisconnectIsReported()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->gateway->failCommand(
        QStringLiteral("set_dut_power"),
        egt::ppk2::application::GatewayError(
            egt::ppk2::application::GatewayErrorKind::Io, QStringLiteral("写入失败")));
    env->service->setDutPower(false);
    env->service->disconnectProbe();
    QVERIFY(waitUntil([&env] { return env->service->snapshot().error.has_value(); }));
    const auto snapshot = env->service->snapshot();
    QVERIFY((snapshot.state) == egt::ppk2::application::ProbeState::Disconnected);
    QVERIFY(snapshot.error->message.contains(QStringLiteral("仍带电")));
    QCOMPARE(snapshot.error->kind, QStringLiteral("io"));
    QVERIFY(snapshot.dutPowerMayPersist);
}

void TestApplication::failedPowerOffWhileConnectedNamesTheRisk()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->gateway->failCommand(
        QStringLiteral("set_dut_power"),
        egt::ppk2::application::GatewayError(
            egt::ppk2::application::GatewayErrorKind::Io, QStringLiteral("写入失败")));
    env->service->setDutPower(false);
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Error));
    const auto snapshot = env->service->snapshot();
    QVERIFY(snapshot.error->message.contains(QStringLiteral("仍带电")));
    QVERIFY(snapshot.dutPowerMayPersist);
}

void TestApplication::losingTheProbeWhilePoweredKeepsTheDoubt()
{
    auto env = makeEnv();
    QVERIFY(connectAndWait(*env));
    env->service->setDutPower(true, true);
    QVERIFY(waitCommand(*env, QStringLiteral("set_dut_power")));
    env->gateway->failCommand(
        QStringLiteral("set_mode"),
        egt::ppk2::application::GatewayError(
            egt::ppk2::application::GatewayErrorKind::DeviceLost, QStringLiteral("拔了")));
    env->service->setMode(MeasurementMode::Ampere);
    QVERIFY(env->listener->waitForState(egt::ppk2::application::ProbeState::Error));
    QVERIFY(env->service->snapshot().dutPowerMayPersist);
    env->service->disconnectProbe();
    QVERIFY(env->service->snapshot().dutPowerMayPersist);
}

void TestApplication::freshServiceClaimsNothing()
{
    auto env = makeEnv();
    const auto snapshot = env->service->snapshot();
    QVERIFY(!snapshot.dutPower);
    QVERIFY(!snapshot.dutPowerMayPersist);
}

int runTestApplication(int argc, char **argv)
{
    TestApplication test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_application.moc"
