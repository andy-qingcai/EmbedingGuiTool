#include "support.h"
#include "tools/ppk2/application/facade.h"
#include "tools/ppk2/module.h"
#include "tools/ppk2/presentation/bridge.h"
#include "tools/ppk2/presentation/chart.h"
#include "tools/ppk2/presentation/envelope.h"
#include "tools/ppk2/presentation/view.h"
#include "tools/ppk2/infrastructure/fake_gateway.h"

#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QWidget>
#include <QtTest>

#include <cmath>
#include <limits>
#include <memory>
#include <mutex>

using egt::ppk2::application::MeasurementMode;
using egt::ppk2::application::ProbeInfo;
using egt::ppk2::application::ProbeSnapshot;
using egt::ppk2::application::ProbeState;
using egt::ppk2::application::Ppk2Api;
using egt::ppk2::application::SampleBatch;
using egt::ppk2::presentation::EnvelopeBuffer;
using egt::ppk2::presentation::Ppk2ToolPane;
using egt::ppk2::presentation::RangeStats;
using egt::ppk2::presentation::PowerChart;
using egt::ppk2::presentation::ProbeBridge;
using egt::ppk2::test::makeBatch;

class TestGui : public QObject {
    Q_OBJECT
private slots:
    // envelope
    void envelopeBuildsMinMaxBuckets();
    void envelopeMarksAllNanRunsAsGaps();
    void envelopeRejectsNonMonotonicAppends();
    void envelopeSynthesisesGapsForForwardJumps();
    void envelopeRingDropsOldestBuckets();
    void envelopeRangeStatsIntegratesCurrent();

    // bridge
    void bridgeEvictsOldestSampleFirst();
    void bridgeKeepsSnapshotAndDropsSamples();
    void bridgeFlushesOnTimer();

    // view
    void paneStartsDisconnectedAndDisabled();
    void paneTracksLifecycleEnablement();
    void paneRendersStatisticsAndCapturePath();
    void paneShowsErrorsInline();
    void paneAsksBeforePoweringTheDut();
    void paneAsksBeforeChangingVoltageWhilePowered();
    void panePowersOffWithoutConfirmation();
    void paneRefreshesDevicesAndConnects();
    void paneRefusesToConnectWithoutASelection();
    void paneStartsAndStopsMeasurement();
    void paneShowsOverflowNotice();
    void chartPaintsTheEnvelope();
    void chartSelectionEmitsRangeStatistics();
    void paneSelectionShowsAggregateStats();

    // module
    void moduleActivateAddsOnePaneAndDeactivateRemovesIt();
};

namespace {

ProbeSnapshot connectedSnapshot(ProbeState state = ProbeState::Connected)
{
    ProbeSnapshot snapshot;
    snapshot.revision = 1;
    snapshot.state = state;
    snapshot.port = QStringLiteral("/dev/cu.fakeA");
    snapshot.identity = egt::ppk2::infrastructure::fakeDefaultIdentity();
    snapshot.vddMv = 5000;
    return snapshot;
}

class FakePpk2Api : public Ppk2Api {
public:
    FakePpk2Api()
    {
        m_snapshot.state = ProbeState::Disconnected;
    }

    QList<ProbeInfo> listDevices() override
    {
        if (failListDevices) {
            throw std::runtime_error("list devices exploded");
        }
        return devices;
    }

    void connectPort(const QString &port) override
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_commands.append(QStringLiteral("connect:%1").arg(port));
            m_connectedPort = port;
            m_snapshot.state = ProbeState::Connected;
            m_snapshot.port = port;
            m_snapshot.identity = egt::ppk2::infrastructure::fakeDefaultIdentity();
        }
        dispatchSnapshot();
    }

    void disconnectProbe() override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++disconnectCount;
        m_snapshot.state = ProbeState::Disconnected;
        m_snapshot.port.reset();
        m_snapshot.identity.reset();
    }

    void setMode(MeasurementMode mode) override
    {
        requireConnected();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_commands.append(QStringLiteral("set_mode"));
        m_snapshot.mode = mode;
    }

    void setSourceVoltage(int millivolts, bool confirmed) override
    {
        requireConnected();
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.dutPower && !confirmed) {
            throw egt::ppk2::domain::ConfirmationRequired(QStringLiteral("needs confirmation"));
        }
        m_commands.append(QStringLiteral("set_source_voltage:%1:%2")
                              .arg(millivolts)
                              .arg(confirmed ? 1 : 0));
        m_snapshot.sourceMv = millivolts;
        m_snapshot.vddMv = millivolts;
    }

    void setDutPower(bool on, bool confirmed) override
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_snapshot.state != ProbeState::Connected
                && m_snapshot.state != ProbeState::Streaming) {
                throw egt::ppk2::domain::InvalidSessionState(QStringLiteral("not connected"));
            }
            if (on && !confirmed) {
                throw egt::ppk2::domain::ConfirmationRequired(QStringLiteral("needs confirmation"));
            }
            m_commands.append(QStringLiteral("set_dut_power:%1:%2")
                                  .arg(on ? 1 : 0)
                                  .arg(confirmed ? 1 : 0));
            m_snapshot.dutPower = on;
        }
        dispatchSnapshot();
    }

    void setResistorRange(std::optional<int> range) override
    {
        requireConnected();
        m_commands.append(QStringLiteral("set_resistor_range"));
        m_snapshot.resistorRange = range;
    }

    void setSpikeFiltering(bool on) override
    {
        requireConnected();
        m_commands.append(QStringLiteral("set_spike_filtering"));
        m_snapshot.spikeFiltering = on;
    }

    void setVdd(int millivolts) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != ProbeState::Connected
            && m_snapshot.state != ProbeState::Streaming) {
            throw egt::ppk2::domain::InvalidSessionState(QStringLiteral("not connected"));
        }
        m_commands.append(QStringLiteral("set_vdd"));
        m_snapshot.vddMv = millivolts;
    }

    void startMeasurement() override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != ProbeState::Connected) {
            throw egt::ppk2::domain::InvalidSessionState(QStringLiteral("not connected"));
        }
        if (!m_snapshot.mode.has_value()) {
            throw egt::ppk2::domain::InvalidSessionState(QStringLiteral("no mode"));
        }
        m_commands.append(QStringLiteral("start"));
        m_snapshot.state = ProbeState::Streaming;
    }

    void stopMeasurement() override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != ProbeState::Streaming) {
            throw egt::ppk2::domain::InvalidSessionState(QStringLiteral("not streaming"));
        }
        m_commands.append(QStringLiteral("stop"));
        m_snapshot.state = ProbeState::Connected;
    }

    ProbeSnapshot snapshot() const override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshot;
    }

    egt::ppk2::application::Unsubscribe subscribe(
        std::shared_ptr<egt::ppk2::application::ProbeListener> listener) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_listeners.push_back(std::move(listener));
        return [] {};
    }

    void shutdown(double, double) override { ++shutdownCount; }

    QList<QString> commands() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_commands;
    }

    QString connectedPort() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_connectedPort;
    }

    void setSnapshot(const ProbeSnapshot &snapshot)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot = snapshot;
    }

    QList<ProbeInfo> devices;
    bool failListDevices = false;
    int disconnectCount = 0;
    int shutdownCount = 0;

private:
    void requireConnected() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != ProbeState::Connected) {
            throw egt::ppk2::domain::InvalidSessionState(QStringLiteral("not connected"));
        }
    }

    void dispatchSnapshot()
    {
        ProbeSnapshot snapshot;
        std::vector<std::shared_ptr<egt::ppk2::application::ProbeListener>> listeners;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            snapshot = m_snapshot;
            listeners = m_listeners;
        }
        for (const auto &listener : listeners) {
            listener->onSnapshot(snapshot);
        }
    }

    mutable std::mutex m_mutex;
    ProbeSnapshot m_snapshot;
    QList<QString> m_commands;
    QString m_connectedPort;
    std::vector<std::shared_ptr<egt::ppk2::application::ProbeListener>> m_listeners;
};

class FakeToolHost : public egt::IToolHost {
public:
    QWidget container;
    QList<egt::PaneSpec> panes;
    QList<QString> errors;
    QList<QString> logs;
    egt::ServiceRegistry registry;

    void addPane(const egt::PaneSpec &pane) override
    {
        panes.append(pane);
        if (pane.create) {
            widgets.append(pane.create(&container));
        }
    }
    void removePane(const QString &id) override
    {
        for (int i = 0; i < panes.size(); ++i) {
            if (panes.at(i).id == id) {
                panes.removeAt(i);
                return;
            }
        }
    }
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override
    {
        return QDir::tempPath() + QStringLiteral("/egt_ppk2_gui_test");
    }
    egt::ServiceRegistry &services() override { return registry; }

    QList<QWidget *> widgets;
};

} // namespace

// ---- envelope -------------------------------------------------------------------

void TestGui::envelopeBuildsMinMaxBuckets()
{
    EnvelopeBuffer envelope(50, 100);
    QVector<float> values;
    for (int i = 0; i < 100; ++i) {
        values.append(static_cast<float>(i));
    }
    envelope.append(makeBatch(0, values));
    QCOMPARE(envelope.size(), 2);
    QCOMPARE(envelope.dropped(), quint64(0));
    const auto buckets = envelope.buckets();
    QCOMPARE(buckets.size(), 2);
    QCOMPARE(buckets.at(0).startIndex, qint64(0));
    QCOMPARE(buckets.at(0).minUa.value_or(-1), 0.0);
    QCOMPARE(buckets.at(0).maxUa.value_or(-1), 49.0);
    QCOMPARE(buckets.at(1).minUa.value_or(-1), 50.0);
    QCOMPARE(buckets.at(1).maxUa.value_or(-1), 99.0);
    QCOMPARE(envelope.latestIndex(), qint64(99));
    QCOMPARE(envelope.window(40, 60).size(), 2);
    QVERIFY(envelope.bucketAt(55).has_value());
    QVERIFY(!envelope.bucketAt(500).has_value());
}

void TestGui::envelopeMarksAllNanRunsAsGaps()
{
    EnvelopeBuffer envelope(2, 10);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    envelope.append(makeBatch(0, {nan, nan}));
    const auto buckets = envelope.buckets();
    QCOMPARE(buckets.size(), 1);
    QVERIFY(buckets.at(0).isGap());
    QVERIFY(!buckets.at(0).midUa().has_value());
}

void TestGui::envelopeRejectsNonMonotonicAppends()
{
    EnvelopeBuffer envelope(50, 10);
    envelope.append(makeBatch(10, {1.0F, 2.0F}));
    bool threw = false;
    try {
        envelope.append(makeBatch(5, {1.0F}));
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestGui::envelopeSynthesisesGapsForForwardJumps()
{
    EnvelopeBuffer envelope(10, 100);
    envelope.append(makeBatch(0, {1.0F}));
    envelope.append(makeBatch(50, {2.0F}));
    const auto buckets = envelope.buckets();
    QVERIFY(buckets.size() >= 5);
    int gaps = 0;
    for (const auto &bucket : buckets) {
        if (bucket.isGap()) {
            ++gaps;
        }
    }
    QVERIFY(gaps >= 3);
}

void TestGui::envelopeRingDropsOldestBuckets()
{
    EnvelopeBuffer envelope(1, 2);
    envelope.append(makeBatch(0, {1.0F, 2.0F, 3.0F}));
    QCOMPARE(envelope.size(), 2);
    QCOMPARE(envelope.dropped(), quint64(1));
    QCOMPARE(envelope.firstIndex().value_or(-1), qint64(1));
    // After eviction the window lookup still finds the retained bucket (a stale
    // ring origin used to shift it by one slot).
    QCOMPARE(envelope.window(2, 3).size(), 1);
    QCOMPARE(envelope.window(2, 3).first().startIndex, qint64(2));
    QVERIFY(envelope.bucketAt(2).has_value());
}

// ---- bridge ---------------------------------------------------------------------

void TestGui::bridgeEvictsOldestSampleFirst()
{
    ProbeBridge bridge(4, 1000);
    int samples = 0;
    int overflow = 0;
    connect(&bridge, &ProbeBridge::samplesReady, this, [&samples](const SampleBatch &) {
        ++samples;
    });
    connect(&bridge, &ProbeBridge::overflowNotice, this, [&overflow](int dropped) {
        overflow += dropped;
    });
    for (int i = 0; i < 6; ++i) {
        bridge.onSamples(makeBatch(i, {1.0F}));
    }
    QCOMPARE(bridge.pending(), 4);
    QCOMPARE(bridge.dropped(), 2);
    bridge.flushNow();
    QCOMPARE(samples, 4);
    QCOMPARE(overflow, 2);
}

void TestGui::bridgeKeepsSnapshotAndDropsSamples()
{
    ProbeBridge bridge(2, 1000);
    int snapshots = 0;
    int samples = 0;
    connect(&bridge, &ProbeBridge::snapshotChanged, this,
            [&snapshots](const ProbeSnapshot &) { ++snapshots; });
    connect(&bridge, &ProbeBridge::samplesReady, this, [&samples](const SampleBatch &) {
        ++samples;
    });
    bridge.onSnapshot(connectedSnapshot());
    bridge.onSamples(makeBatch(0, {1.0F}));
    bridge.onSamples(makeBatch(1, {1.0F}));
    QCOMPARE(bridge.pending(), 2);
    bridge.flushNow();
    QCOMPARE(snapshots, 1);
    QCOMPARE(samples, 1);
}

void TestGui::bridgeFlushesOnTimer()
{
    ProbeBridge bridge(10, 20);
    int samples = 0;
    connect(&bridge, &ProbeBridge::samplesReady, this, [&samples](const SampleBatch &) {
        ++samples;
    });
    bridge.start();
    bridge.onSamples(makeBatch(0, {1.0F}));
    QVERIFY(QTest::qWaitFor([&samples] { return samples == 1; }, 1000));
    bridge.stop();
}

// ---- view -----------------------------------------------------------------------

void TestGui::paneStartsDisconnectedAndDisabled()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    auto *start = pane.findChild<QPushButton *>(QStringLiteral("startButton"));
    auto *stop = pane.findChild<QPushButton *>(QStringLiteral("stopButton"));
    auto *disconnect = pane.findChild<QPushButton *>(QStringLiteral("disconnectButton"));
    auto *device = pane.findChild<QComboBox *>(QStringLiteral("deviceCombo"));
    QVERIFY(start && stop && disconnect && device);
    QVERIFY(!start->isEnabled());
    QVERIFY(!stop->isEnabled());
    QVERIFY(!disconnect->isEnabled());
    QCOMPARE(device->count(), 1);
    QCOMPARE(device->itemText(0), QStringLiteral("未枚举"));
    QVERIFY(!pane.errorVisible());
}

void TestGui::paneTracksLifecycleEnablement()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    auto *start = pane.findChild<QPushButton *>(QStringLiteral("startButton"));
    auto *stop = pane.findChild<QPushButton *>(QStringLiteral("stopButton"));
    auto *connectButton = pane.findChild<QPushButton *>(QStringLiteral("connectButton"));
    auto *disconnect = pane.findChild<QPushButton *>(QStringLiteral("disconnectButton"));
    auto *mode = pane.findChild<QComboBox *>(QStringLiteral("modeCombo"));

    pane.applySnapshot(connectedSnapshot(ProbeState::Connecting));
    QVERIFY(!start->isEnabled());
    QVERIFY(!connectButton->isEnabled());
    QVERIFY(disconnect->isEnabled());

    pane.applySnapshot(connectedSnapshot(ProbeState::Connected));
    QVERIFY(start->isEnabled());
    QVERIFY(!stop->isEnabled());
    QVERIFY(connectButton->isEnabled() == false);
    QVERIFY(mode->isEnabled());

    pane.applySnapshot(connectedSnapshot(ProbeState::Streaming));
    QVERIFY(!start->isEnabled());
    QVERIFY(stop->isEnabled());
}

void TestGui::paneRendersStatisticsAndCapturePath()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    ProbeSnapshot snapshot = connectedSnapshot(ProbeState::Connected);
    snapshot.stats.nSamples = 120;
    snapshot.stats.durationS = 0.0012;
    snapshot.stats.meanUa = 12.5;
    snapshot.stats.minUa = 1.0;
    snapshot.stats.maxUa = 500.0;
    snapshot.stats.chargeUc = 0.0015;
    snapshot.stats.energyUj = 0.0075;
    snapshot.stats.missedSamples = 3;
    snapshot.stats.measuredRateHz = 99000.0;
    snapshot.capturePath = QStringLiteral("/tmp/sessions/ppk2_x/cap_1.npz");
    pane.applySnapshot(snapshot);
    pane.applyStats(snapshot);
    QVERIFY(pane.findChild<QLabel *>(QStringLiteral("samplesLabel"))
                ->text()
                .contains(QStringLiteral("120")));
    QVERIFY(pane.findChild<QLabel *>(QStringLiteral("meanLabel"))
                ->text()
                .contains(QStringLiteral("12.5")));
    QVERIFY(pane.findChild<QLabel *>(QStringLiteral("maxLabel"))
                ->text()
                .contains(QStringLiteral("500")));
    QVERIFY(pane.findChild<QLabel *>(QStringLiteral("missedLabel"))
                ->text()
                .contains(QStringLiteral("3")));
    QVERIFY(pane.findChild<QLabel *>(QStringLiteral("captureLabel"))
                ->text()
                .contains(QStringLiteral("cap_1.npz")));
}

void TestGui::paneShowsErrorsInline()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    ProbeSnapshot snapshot = connectedSnapshot(ProbeState::Error);
    snapshot.error = egt::ppk2::application::ProbeErrorInfo{
        QStringLiteral("device_lost"), QStringLiteral("USB 已拔出"), 1};
    pane.applySnapshot(snapshot);
    QVERIFY(pane.errorVisible());
    QVERIFY(pane.errorText().contains(QStringLiteral("USB 已拔出")));
}

void TestGui::paneAsksBeforePoweringTheDut()
{
    auto api = std::make_shared<FakePpk2Api>();
    int confirmCalls = 0;
    bool answer = false;
    QString titleSeen;
    QString messageSeen;
    Ppk2ToolPane pane(api, [&](const QString &title, const QString &message) {
        ++confirmCalls;
        titleSeen = title;
        messageSeen = message;
        return answer;
    });
    ProbeSnapshot snapshot = connectedSnapshot();
    snapshot.mode = MeasurementMode::Source;
    snapshot.sourceMv = 3000;
    api->setSnapshot(snapshot);
    pane.applySnapshot(snapshot);
    auto *dut = pane.findChild<QPushButton *>(QStringLiteral("dutButton"));

    dut->click(); // user says No
    QCOMPARE(confirmCalls, 1);
    QVERIFY(titleSeen.contains(QStringLiteral("上电")));
    QVERIFY(messageSeen.contains(QStringLiteral("/dev/cu.fakeA")));
    QVERIFY(api->commands().isEmpty());

    answer = true;
    dut->click();
    QCOMPARE(confirmCalls, 2);
    const auto commands = api->commands();
    QCOMPARE(commands.size(), 1);
    QCOMPARE(commands.first(), QStringLiteral("set_dut_power:1:1"));
}

void TestGui::paneAsksBeforeChangingVoltageWhilePowered()
{
    auto api = std::make_shared<FakePpk2Api>();
    int confirmCalls = 0;
    bool answer = false;
    QString messageSeen;
    Ppk2ToolPane pane(api, [&](const QString &, const QString &message) {
        ++confirmCalls;
        messageSeen = message;
        return answer;
    });
    ProbeSnapshot snapshot = connectedSnapshot();
    snapshot.dutPower = true;
    snapshot.sourceMv = 3000;
    api->setSnapshot(snapshot);
    pane.applySnapshot(snapshot);
    auto *spin = pane.findChild<QSpinBox *>(QStringLiteral("sourceSpin"));
    auto *button = pane.findChild<QPushButton *>(QStringLiteral("setVoltageButton"));

    spin->setValue(3000);
    button->click(); // No
    QCOMPARE(confirmCalls, 1);
    QVERIFY(messageSeen.contains(QStringLiteral("3000 mV")));
    QVERIFY(api->commands().isEmpty());

    answer = true;
    button->click();
    QCOMPARE(confirmCalls, 2);
    QCOMPARE(api->commands().first(), QStringLiteral("set_source_voltage:3000:1"));
}

void TestGui::panePowersOffWithoutConfirmation()
{
    auto api = std::make_shared<FakePpk2Api>();
    int confirmCalls = 0;
    Ppk2ToolPane pane(api, [&](const QString &, const QString &) {
        ++confirmCalls;
        return true;
    });
    ProbeSnapshot snapshot = connectedSnapshot();
    snapshot.dutPower = true;
    api->setSnapshot(snapshot);
    pane.applySnapshot(snapshot);
    auto *dut = pane.findChild<QPushButton *>(QStringLiteral("dutButton"));
    dut->click();
    QCOMPARE(confirmCalls, 0);
    QCOMPARE(api->commands().first(), QStringLiteral("set_dut_power:0:0"));
}

void TestGui::paneRefreshesDevicesAndConnects()
{
    auto api = std::make_shared<FakePpk2Api>();
    api->devices = {ProbeInfo{QStringLiteral("/dev/cu.ppk2"), QStringLiteral("PPK2")}};
    int confirmCalls = 0;
    Ppk2ToolPane pane(api, [&](const QString &, const QString &) {
        ++confirmCalls;
        return true;
    });
    auto *refresh = pane.findChild<QPushButton *>(QStringLiteral("refreshButton"));
    auto *combo = pane.findChild<QComboBox *>(QStringLiteral("deviceCombo"));
    auto *connectButton = pane.findChild<QPushButton *>(QStringLiteral("connectButton"));

    refresh->click();
    QCOMPARE(confirmCalls, 1); // the first scan asks first
    QVERIFY(QTest::qWaitFor([&combo] {
        return combo->count() == 1
            && combo->itemData(0).toString() == QStringLiteral("/dev/cu.ppk2");
    }, 2000));
    QCOMPARE(combo->itemData(0).toString(), QStringLiteral("/dev/cu.ppk2"));
    connectButton->click();
    QCOMPARE(api->connectedPort(), QStringLiteral("/dev/cu.ppk2"));
    QVERIFY(!pane.errorVisible());
}

void TestGui::paneRefusesToConnectWithoutASelection()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    auto *connectButton = pane.findChild<QPushButton *>(QStringLiteral("connectButton"));
    connectButton->click();
    QVERIFY(pane.errorVisible());
    QVERIFY(pane.errorText().contains(QStringLiteral("请先刷新")));
    QVERIFY(api->connectedPort().isEmpty());
}

void TestGui::paneStartsAndStopsMeasurement()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    ProbeSnapshot snapshot = connectedSnapshot();
    snapshot.mode = MeasurementMode::Ampere;
    api->setSnapshot(snapshot);
    pane.applySnapshot(snapshot);
    auto *start = pane.findChild<QPushButton *>(QStringLiteral("startButton"));
    start->click();
    QVERIFY(api->commands().contains(QStringLiteral("start")));

    snapshot.state = ProbeState::Streaming;
    api->setSnapshot(snapshot);
    pane.applySnapshot(snapshot);
    auto *stop = pane.findChild<QPushButton *>(QStringLiteral("stopButton"));
    stop->click();
    QVERIFY(api->commands().contains(QStringLiteral("stop")));
}

void TestGui::paneShowsOverflowNotice()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    auto *notice = pane.findChild<QLabel *>(QStringLiteral("noticeLabel"));
    pane.showOverflow(17);
    QVERIFY(!notice->isHidden());
    QVERIFY(notice->text().contains(QStringLiteral("17")));
}

void TestGui::chartPaintsTheEnvelope()
{
    EnvelopeBuffer envelope(50, 1000);
    QVector<float> values;
    for (int i = 0; i < 500; ++i) {
        values.append(static_cast<float>(i % 100));
    }
    envelope.append(makeBatch(0, values));
    PowerChart chart;
    chart.resize(640, 320);
    chart.setEnvelope(&envelope);
    chart.setWindowSeconds(std::nullopt);
    const QImage image = chart.grab().toImage();
    QVERIFY(!image.isNull());
    bool sawBlue = false;
    for (int x = 60; x < image.width() - 20 && !sawBlue; ++x) {
        for (int y = 10; y < image.height() - 30; ++y) {
            const QColor color = image.pixelColor(x, y);
            if (color.blue() > 150 && color.blue() > color.red() + 40) {
                sawBlue = true;
                break;
            }
        }
    }
    QVERIFY(sawBlue);
}

void TestGui::envelopeRangeStatsIntegratesCurrent()
{
    EnvelopeBuffer envelope(50, 1000);
    QVector<float> values;
    for (int i = 0; i < 100; ++i) {
        values.append(static_cast<float>(i));
    }
    envelope.append(makeBatch(0, values));
    const RangeStats stats = envelope.rangeStats(0, 100);
    QVERIFY(stats.has);
    QCOMPARE(stats.samples, qint64(100));
    QVERIFY(qFuzzyCompare(stats.meanUa, 49.5));
    QVERIFY(qFuzzyCompare(stats.minUa, 0.0));
    QVERIFY(qFuzzyCompare(stats.maxUa, 99.0));
    QVERIFY(qFuzzyCompare(stats.chargeUc, 4950.0 / 100000.0));
    QVERIFY(qFuzzyCompare(stats.durationS, 0.001));
}

void TestGui::chartSelectionEmitsRangeStatistics()
{
    EnvelopeBuffer envelope(50, 1000);
    QVector<float> values;
    for (int i = 0; i < 1000; ++i) {
        values.append(static_cast<float>(i % 200));
    }
    envelope.append(makeBatch(0, values));
    PowerChart chart;
    chart.resize(640, 320);
    chart.setEnvelope(&envelope);
    chart.setWindowSeconds(std::nullopt);
    chart.show();
    QSignalSpy spy(&chart, &PowerChart::selectionChanged);
    QVERIFY(spy.isValid());
    QTest::mousePress(&chart, Qt::LeftButton, Qt::ShiftModifier, QPoint(100, 100));
    QTest::mouseMove(&chart, QPoint(400, 100));
    QTest::mouseRelease(&chart, Qt::LeftButton, Qt::ShiftModifier, QPoint(400, 100));
    QCOMPARE(spy.count(), 1);
    QVERIFY(chart.hasSelection());
    const QList<QVariant> args = spy.takeFirst();
    const RangeStats stats = args.at(0).value<RangeStats>();
    QVERIFY(stats.has);
    QVERIFY(stats.samples > 0);
    QVERIFY(chart.selectionEndS() > chart.selectionStartS());
}

void TestGui::paneSelectionShowsAggregateStats()
{
    auto api = std::make_shared<FakePpk2Api>();
    Ppk2ToolPane pane(api);
    pane.resize(900, 700);
    pane.show();
    QVector<float> values;
    for (int i = 0; i < 1000; ++i) {
        values.append(static_cast<float>(i % 200));
    }
    pane.applyBatch(makeBatch(0, values));
    auto *chart = pane.findChild<PowerChart *>(QStringLiteral("chart"));
    auto *label = pane.findChild<QLabel *>(QStringLiteral("selectionLabel"));
    QVERIFY(chart != nullptr);
    QVERIFY(label != nullptr);
    QVERIFY(label->isHidden());
    QCOMPARE(chart->refreshIntervalMs(), 16);
    QTest::mousePress(chart, Qt::LeftButton, Qt::ShiftModifier, QPoint(100, 100));
    QTest::mouseMove(chart, QPoint(400, 100));
    QTest::mouseRelease(chart, Qt::LeftButton, Qt::ShiftModifier, QPoint(400, 100));
    QVERIFY(!label->isHidden());
    QVERIFY(label->text().contains(QStringLiteral("均值")));
    QVERIFY(label->text().contains(QStringLiteral("电荷")));
}

// ---- module ---------------------------------------------------------------------

void TestGui::moduleActivateAddsOnePaneAndDeactivateRemovesIt()
{
    FakeToolHost host;
    auto module = egt::createPpk2Module();
    QCOMPARE(module->id(), QStringLiteral("ppk2"));
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.first().id, QStringLiteral("ppk2.main"));
    QCOMPARE(host.widgets.size(), 1);
    QVERIFY(host.errors.isEmpty()); // activation neither enumerates nor opens a port
    module->deactivate();
    QVERIFY(host.errors.isEmpty());
    module->deactivate(); // idempotent
}

int runTestGui(int argc, char **argv)
{
    TestGui test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_gui.moc"
