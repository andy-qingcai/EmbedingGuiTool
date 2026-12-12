#include "core/SeriesBuffer.h"
#include "platform/RecordHighlighter.h"
#include "tools/plot/PlotChart.h"
#include "tools/plot/domain/LineParser.h"
#include "tools/plot/domain/ParserSpec.h"
#include "tools/plot/PlotPane.h"
#include "tools/plot/PlotChart.h"
#include "tools/serial/application/SerialService.h"
#include "tools/serial/presentation/SerialSessionView.h"
#include "tools/plot/infrastructure/NetworkSource.h"
#include <QPlainTextEdit>
#include <QTcpServer>
#include <QTextBlock>
#include <QTextDocument>
#include <QTcpSocket>
#include <QComboBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

#include <QApplication>
#include <QImage>
#include <QPixmap>
#include <QtTest>

#include <cmath>
#include <vector>

class TestPlot : public QObject {
    Q_OBJECT
private slots:
    void resetViewShowsEveryRetainedRegion();
    void numberColumnsParseRows();
    void capturePrefixStripsDirections();
    void keyValuePairsParse();
    void parserSpecParsesRows();
    void printfRulesSplitDifferentMessages();
    void networkSourceReadsLoopbackTcp();
    void paneOpensAndPlotsASimulatedSession();
    void hoverDrawsAReadout();
    void refreshTimerPaintsWhileIdle();
    void xRangeNeverStartsBeforeZero();
    void followLatestTracksTheNewestData();
    void chartSupportsMoreThanEightSeries();
    void hiddenSeriesDoesNotDriveTheView();
    void idleRepaintsReuseTheBucketCache();
    void paneShowsSerialAndNetworkSourcesTogether();
    void paneClosesTheSessionItOpenedWhenDetached();
    void paneLeavesAnExternallyOpenedSessionAlive();
    void serialViewHighlightsTheRecordNearestATimestamp();
    void chartEmitsTheNearestCurveOnHover();
    void paneForwardsAHoverToTheSerialHighlighter();
    void serialViewPausesOnlyTheDisplay();
    void serialViewKeepsTextAfterTheSessionCloses();
    void serialViewKeepsAnchorsCorrectAsLaterBatchesArrive();
    void serialViewShiftsAnchorsWhenOldBlocksEvict();
    void paneFreezesWhenItsSerialSessionIsPaused();
};

namespace {
class TestPauseController final : public egt::IStreamPauseController {
public:
    void setPaused(const QString &sessionId, bool paused) override
    {
        if (m_paused.value(sessionId, false) == paused) {
            return;
        }
        m_paused.insert(sessionId, paused);
        for (egt::IStreamPauseListener *listener : m_listeners) {
            listener->onStreamPaused(sessionId, paused);
        }
    }

    bool isPaused(const QString &sessionId) const override
    {
        return m_paused.value(sessionId, false);
    }

    void addListener(egt::IStreamPauseListener *listener) override
    {
        if (!m_listeners.contains(listener)) {
            m_listeners.append(listener);
        }
    }

    void removeListener(egt::IStreamPauseListener *listener) override
    {
        m_listeners.removeAll(listener);
    }

private:
    QHash<QString, bool> m_paused;
    QList<egt::IStreamPauseListener *> m_listeners;
};

class RecordingHighlighter final : public egt::IRecordHighlighter {
public:
    bool highlightAt(const QString &sessionId, qint64 timestampNs) override
    {
        session = sessionId;
        timestamp = timestampNs;
        ++calls;
        return true;
    }

    void clearHighlight(const QString &) override { ++clears; }

    QString session;
    qint64 timestamp = 0;
    int calls = 0;
    int clears = 0;
};

bool isSeriesBlue(const QColor &color)
{
    return color.blue() > 150 && color.blue() > color.red() + 40
        && color.blue() > color.green() + 20;
}
}

void TestPlot::resetViewShowsEveryRetainedRegion()
{
    PlotChart chart;
    chart.resize(900, 400);
    chart.setSeriesCount(1);
    SeriesBuffer *series = chart.series(0);
    QVERIFY(series != nullptr);

    // More points than the raw ring holds: the oldest ones are summarized into
    // history blocks. The old implementation dropped them, so a zoomed-out view
    // showed a hole on the left instead of data.
    constexpr int kCount = 1100000;
    std::vector<PlotPoint> points(static_cast<size_t>(kCount));
    for (int i = 0; i < kCount; ++i) {
        const double x = static_cast<double>(i) / 10.0;
        points[static_cast<size_t>(i)] = {x, std::sin(x / 40.0)};
    }
    series->append(points.data(), static_cast<qsizetype>(points.size()));
    QVERIFY(series->summarizedPoints() > 0);

    chart.resetView();
    const QRectF view = chart.xRange();
    QVERIFY(view.left() <= 0.001);
    QVERIFY(view.right() >= 109999.0);

    const QImage image = chart.grab().toImage();
    QVERIFY(!image.isNull());
    // Sample vertical strips across the plot. Every strip must carry at least
    // one blue series pixel, including the far-left one backed only by history.
    const int left = 40;
    const int plotWidth = chart.width() - 48;
    const int top = 12;
    const int bottom = chart.height() - 22;
    int stripsWithData = 0;
    for (int strip = 0; strip < 10; ++strip) {
        const int x0 = left + plotWidth * strip / 10;
        const int x1 = left + plotWidth * (strip + 1) / 10;
        bool found = false;
        for (int x = x0; x < x1 && !found; ++x) {
            for (int y = top; y < bottom; ++y) {
                if (isSeriesBlue(image.pixelColor(x, y))) {
                    found = true;
                    break;
                }
            }
        }
        stripsWithData += found ? 1 : 0;
    }
    QCOMPARE(stripsWithData, 10);
}

void TestPlot::numberColumnsParseRows()
{
    auto values = egt::plot::parseNumberColumns(QByteArrayLiteral("t=4.0 temp=21.94 hum=53.5"));
    QCOMPARE(values, QList<double>({4.0, 21.94, 53.5}));
    values = egt::plot::parseNumberColumns(QByteArrayLiteral("1, -2.5, 3e2"));
    QCOMPARE(values, QList<double>({1.0, -2.5, 300.0}));
    QVERIFY(egt::plot::parseNumberColumns(QByteArrayLiteral("no numbers")).isEmpty());
}

void TestPlot::capturePrefixStripsDirections()
{
    auto line = egt::plot::splitCapturePrefix(
        QByteArrayLiteral("[2026-12-10 22:00:00.123] RX t=4.0 temp=21.9"));
    QVERIFY(line.isCapture);
    QVERIFY(line.received);
    QCOMPARE(line.text, QByteArrayLiteral("t=4.0 temp=21.9"));
    line = egt::plot::splitCapturePrefix(
        QByteArrayLiteral("[2026-12-10 22:00:00.123] TX hello"));
    QVERIFY(line.isCapture);
    QVERIFY(!line.received);
    line = egt::plot::splitCapturePrefix(QByteArrayLiteral("plain 1 2"));
    QVERIFY(!line.isCapture);
    QVERIFY(line.received);
}

void TestPlot::keyValuePairsParse()
{
    const auto pairs = egt::plot::parseKeyValues(QByteArrayLiteral("t=4.0 temp=21.9 hum=53.5"));
    QCOMPARE(pairs.value(QStringLiteral("t")), 4.0);
    QCOMPARE(pairs.value(QStringLiteral("temp")), 21.9);
    QCOMPARE(pairs.size(), 3);
    QVERIFY(egt::plot::parseKeyValues(QByteArrayLiteral("1,2,3")).isEmpty());
}

void TestPlot::parserSpecParsesRows()
{
    egt::plot::ParserSpec autoSpec;
    auto row = egt::plot::parseRow(QByteArrayLiteral("t=4.0 temp=21.9 hum=53.5"),
                                  autoSpec, 0);
    QCOMPARE(row.x, 4.0);
    QCOMPARE(row.values.size(), 2);
    QCOMPARE(row.values[0].first, QStringLiteral("temp"));
    QCOMPARE(row.values[0].second, 21.9);

    egt::plot::ParserSpec delimited;
    delimited.kind = egt::plot::ParseKind::Delimited;
    delimited.delimiter = QStringLiteral(",");
    row = egt::plot::parseRow(QByteArrayLiteral("1,2.5,3.5"), delimited, 0);
    QCOMPARE(row.x, 1.0);
    QCOMPARE(row.values.size(), 2);
    QCOMPARE(row.values[1].second, 3.5);

    egt::plot::ParserSpec regex;
    regex.kind = egt::plot::ParseKind::Regex;
    regex.pattern = QStringLiteral("t=(?<t>[\\d.]+) temp=(?<temp>[\\d.]+)");
    QString error;
    QVERIFY(regex.validate(&error));
    row = egt::plot::parseRow(QByteArrayLiteral("t=7 temp=42"), regex, 0);
    QCOMPARE(row.x, 7.0);
    QCOMPARE(row.values.size(), 1);
    QCOMPARE(row.values[0].first, QStringLiteral("temp"));
    QCOMPARE(row.values[0].second, 42.0);
    regex.pattern = QStringLiteral("no groups");
    QVERIFY(!regex.validate(&error));
}

void TestPlot::paneOpensAndPlotsASimulatedSession()
{
    QTemporaryDir dir;
    egt::serial::SerialService serial(dir.path());
    PlotPane pane(&serial, nullptr, nullptr);
    pane.show();
    auto *combo = pane.findChild<QComboBox *>(QStringLiteral("plot.source"));
    auto *openButton = pane.findChild<QPushButton *>(QStringLiteral("plot.openSerial"));
    QVERIFY(combo != nullptr);
    QVERIFY(openButton != nullptr);
    combo->setEditText(QStringLiteral("sim://sensor"));
    openButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(!serial.sessions().isEmpty(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(
        serial.sessions().first().state == egt::serial::SessionState::Open, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(pane.findChild<PlotChart *>()->series(0)->size() > 0, 4000);
    pane.shutdown();
    serial.shutdown();
}

void TestPlot::hoverDrawsAReadout()
{
    PlotChart chart;
    chart.resize(800, 400);
    chart.setSeriesCount(2);
    chart.setSeriesName(0, QStringLiteral("temp"));
    std::vector<PlotPoint> points(1000);
    for (int i = 0; i < 1000; ++i) {
        points[static_cast<size_t>(i)] = {i / 10.0, std::sin(i / 20.0)};
    }
    chart.series(0)->append(points.data(), static_cast<qsizetype>(points.size()));
    chart.resetView();
    chart.show();
    QCoreApplication::processEvents();
    const QImage before = chart.grab().toImage();
    QTest::mouseMove(&chart, QPoint(400, 200));
    QCoreApplication::processEvents();
    const QImage after = chart.grab().toImage();
    QVERIFY(before != after);
}

void TestPlot::refreshTimerPaintsWhileIdle()
{
    PlotChart chart;
    chart.resize(400, 240);
    QCOMPARE(chart.refreshIntervalMs(), 16);
    chart.setRefreshIntervalMs(33);
    QCOMPARE(chart.refreshIntervalMs(), 33);
    QSignalSpy spy(&chart, &PlotChart::painted);
    chart.show();
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 3, 1000);
}

void TestPlot::xRangeNeverStartsBeforeZero()
{
    PlotChart chart;
    chart.setXRange(-5, 5);
    QCOMPARE(chart.xRange().left(), 0.0);
    chart.resetView();
    QVERIFY(chart.xRange().left() >= 0.0);
}

void TestPlot::followLatestTracksTheNewestData()
{
    PlotChart chart;
    chart.setSeriesCount(1);
    std::vector<PlotPoint> points;
    for (int i = 0; i <= 200; ++i) {
        points.push_back({static_cast<double>(i), std::sin(i / 10.0)});
    }
    chart.series(0)->append(points.data(), static_cast<qsizetype>(points.size()));
    chart.followLatest();
    QVERIFY(chart.xRange().left() >= 0.0);
    QVERIFY(chart.xRange().right() >= 200.0);
    QVERIFY(chart.xRange().width() <= 10.01);
}

void TestPlot::chartSupportsMoreThanEightSeries()
{
    PlotChart chart;
    chart.setSeriesCount(PlotChart::kMaxSeries);
    QCOMPARE(chart.seriesCount(), PlotChart::kMaxSeries);
    QVERIFY(chart.series(11) != nullptr);
    chart.setSeriesName(11, QStringLiteral("eleven"));
    QCOMPARE(chart.seriesName(11), QStringLiteral("eleven"));
    chart.setSeriesColorIndex(11, 17);
    QCOMPARE(chart.seriesColorIndex(11), 17);
    QVERIFY(PlotChart::paletteColor(17) != PlotChart::paletteColor(18));
    chart.setSeriesVisible(11, false);
    QVERIFY(!chart.seriesVisible(11));
    chart.setSeriesVisible(11, true);
    QVERIFY(chart.seriesVisible(11));

    // Reducing the count releases buffers; the cap is still enforced.
    chart.setSeriesCount(4);
    QCOMPARE(chart.seriesCount(), 4);
    QVERIFY(chart.series(11) == nullptr);
    chart.setSeriesCount(999);
    QCOMPARE(chart.seriesCount(), PlotChart::kMaxSeries);
}

void TestPlot::hiddenSeriesDoesNotDriveTheView()
{
    PlotChart chart;
    chart.resize(640, 320);
    chart.setSeriesCount(2);
    std::vector<PlotPoint> low;
    std::vector<PlotPoint> high;
    for (int i = 0; i <= 100; ++i) {
        low.push_back({static_cast<double>(i), 0.0});
        high.push_back({static_cast<double>(i), 1000.0});
    }
    chart.series(0)->append(low.data(), static_cast<qsizetype>(low.size()));
    chart.series(1)->append(high.data(), static_cast<qsizetype>(high.size()));
    chart.setSeriesVisible(1, false);
    chart.followLatest();
    chart.grab(); // force a paint that recomputes the y range
    QVERIFY(chart.xRange().top() > -10.0);
    QVERIFY(chart.xRange().bottom() < 10.0);
}

void TestPlot::idleRepaintsReuseTheBucketCache()
{
    PlotChart chart;
    chart.resize(400, 240);
    chart.setSeriesCount(2);
    chart.setXRange(0, 10);
    for (int i = 0; i < 10; ++i) {
        chart.series(0)->append(i * 0.5, std::sin(i * 0.3));
        chart.series(1)->append(i * 0.5, std::cos(i * 0.3));
    }
    chart.grab();
    const quint64 first = chart.bucketRebuildCount();
    QVERIFY(first >= 1);
    chart.grab();
    QCOMPARE(chart.bucketRebuildCount(), first);

    // New data changes the buffer revision and must refold both series.
    chart.series(0)->append(5.5, 0.25);
    chart.grab();
    QVERIFY(chart.bucketRebuildCount() > first);
    const quint64 afterAppend = chart.bucketRebuildCount();
    chart.grab();
    QCOMPARE(chart.bucketRebuildCount(), afterAppend);

    // A viewport change (here a resize) also invalidates the cache.
    chart.resize(520, 240);
    chart.grab();
    QVERIFY(chart.bucketRebuildCount() > afterAppend);
}

void TestPlot::paneShowsSerialAndNetworkSourcesTogether()
{
    QTemporaryDir dir;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    egt::serial::SerialService serial(dir.path());
    egt::plot::NetworkSource network;
    PlotPane pane(&serial, &network, nullptr);
    pane.resize(900, 600);
    pane.show();
    auto *combo = pane.findChild<QComboBox *>(QStringLiteral("plot.source"));
    auto *openButton = pane.findChild<QPushButton *>(QStringLiteral("plot.openSerial"));
    auto *chart = pane.findChild<PlotChart *>();
    QVERIFY(combo != nullptr);
    QVERIFY(openButton != nullptr);
    QVERIFY(chart != nullptr);

    // First source: the simulated serial sensor, attached through the real
    // open path (DTR/RTS do not exist on sim://).
    combo->setEditText(QStringLiteral("sim://sensor"));
    openButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(!serial.sessions().isEmpty(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(
        serial.sessions().first().state == egt::serial::SessionState::Open, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(chart->series(0)->size() > 0, 4000);

    // Second source: loopback TCP text lines. It must get its own parser and
    // its own chart slots while the first source keeps plotting.
    combo->setEditText(QStringLiteral("tcp://127.0.0.1:%1").arg(server.serverPort()));
    openButton->click();
    QVERIFY(QTest::qWaitFor([&server]() { return server.hasPendingConnections(); }, 3000));
    QTcpSocket *socket = server.nextPendingConnection();
    QVERIFY(socket != nullptr);
    // The pane attaches only after the session turns Open; a socket does not
    // replay bytes that arrived before a listener existed, so keep feeding.
    QTimer feeder;
    int line = 0;
    connect(&feeder, &QTimer::timeout, socket, [socket, &line]() {
        socket->write(QByteArray::number(line) + " "
                      + QByteArray::number(line * 2) + "\n");
        socket->flush();
        ++line;
    });
    feeder.start(20);

    QTRY_VERIFY_WITH_TIMEOUT(chart->seriesCount() >= 3, 4000);
    // The first source's earlier names were written when it was alone; wait
    // for its next batch to pick up the source prefix as well.
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&]() {
            bool serialNamed = false;
            bool networkNamed = false;
            for (int index = 0; index < chart->seriesCount(); ++index) {
                const QString name = chart->seriesName(index);
                serialNamed = serialNamed || name.contains(QStringLiteral("serial-1."));
                networkNamed = networkNamed || name.contains(QStringLiteral("net-1."));
            }
            return serialNamed && networkNamed;
        }()),
        4000);
    feeder.stop();
    pane.shutdown();
    serial.shutdown();
    network.shutdown();
}

void TestPlot::printfRulesSplitDifferentMessages()
{
    egt::plot::ParserSpec spec;
    spec.kind = egt::plot::ParseKind::Printf;
    spec.pattern = QStringLiteral(
        "TEMP :: T=%f,H=%f | time,temp,hum\n"
        "ACC :: A=%f,%f,%f | time,ax,ay,az");
    QString error;
    QVERIFY2(spec.validate(&error), qPrintable(error));
    auto row = egt::plot::parseRow(QByteArrayLiteral("T=1.5,H=42.0"), spec, 9);
    QCOMPARE(row.x, 1.5);
    QCOMPARE(row.values.size(), 1);
    QCOMPARE(row.values[0].first, QStringLiteral("temp"));
    QCOMPARE(row.values[0].second, 42.0);
    row = egt::plot::parseRow(QByteArrayLiteral("A=2.0,3.0,4.0"), spec, 9);
    QCOMPARE(row.x, 2.0);
    QCOMPARE(row.values.size(), 2);
    QCOMPARE(row.values[0].first, QStringLiteral("ax"));
    QVERIFY(egt::plot::parseRow(QByteArrayLiteral("noise"), spec, 9).values.isEmpty());
}

void TestPlot::networkSourceReadsLoopbackTcp()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    egt::plot::NetworkSource source;
    struct Collector : egt::IRawSourceListener {
        QByteArray bytes;
        void onRawChunk(const egt::RawChunk &chunk) override { bytes += chunk.bytes; }
    } collector;
    source.subscribe(&collector);
    QString error;
    const QString id = source.openSession(
        egt::SourceOpenRequest{QStringLiteral("tcp://127.0.0.1:%1")
                                   .arg(server.serverPort()), 115200, false},
        &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    QVERIFY(QTest::qWaitFor([&server]() { return server.hasPendingConnections(); }, 3000));
    QTcpSocket *socket = server.nextPendingConnection();
    QVERIFY(socket != nullptr);
    socket->write("1 2.5\n");
    socket->flush();
    QTRY_VERIFY_WITH_TIMEOUT(collector.bytes.contains("2.5"), 3000);
    QCOMPARE(source.sourceSessions().size(), 1);
    source.closeSession(id);
    source.shutdown();
}

void TestPlot::paneClosesTheSessionItOpenedWhenDetached()
{
    QTemporaryDir dir;
    egt::serial::SerialService serial(dir.path());
    PlotPane pane(&serial, nullptr, nullptr);
    pane.show();
    auto *combo = pane.findChild<QComboBox *>(QStringLiteral("plot.source"));
    auto *openButton = pane.findChild<QPushButton *>(QStringLiteral("plot.openSerial"));
    auto *detachButton = pane.findChild<QPushButton *>(QStringLiteral("plot.detach"));
    QVERIFY(combo != nullptr);
    QVERIFY(openButton != nullptr);
    QVERIFY(detachButton != nullptr);
    combo->setEditText(QStringLiteral("sim://sensor"));
    openButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(
        serial.sessions().size() == 1
            && serial.sessions().first().state == egt::serial::SessionState::Open,
        3000);
    QTRY_VERIFY_WITH_TIMEOUT(pane.findChild<PlotChart *>()->series(0)->size() > 0, 4000);

    detachButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&serial]() {
            const auto sessions = serial.sessions();
            return sessions.isEmpty()
                || std::all_of(sessions.cbegin(), sessions.cend(),
                               [](const egt::serial::SessionSnapshot &snapshot) {
                                   return snapshot.state == egt::serial::SessionState::Closed;
                               });
        }()),
        3000);
    pane.shutdown();
    serial.shutdown();
}

void TestPlot::paneLeavesAnExternallyOpenedSessionAlive()
{
    QTemporaryDir dir;
    egt::serial::SerialService serial(dir.path());
    QString error;
    const QString sessionId = serial.openSession(
        egt::SourceOpenRequest{QStringLiteral("sim://sensor"), 115200, false}, &error);
    QVERIFY2(!sessionId.isEmpty(), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        serial.sessions().size() == 1
            && serial.sessions().first().state == egt::serial::SessionState::Open,
        3000);

    PlotPane pane(&serial, nullptr, nullptr);
    pane.show();
    auto *combo = pane.findChild<QComboBox *>(QStringLiteral("plot.source"));
    auto *attachButton = pane.findChild<QPushButton *>(QStringLiteral("plot.attach"));
    auto *detachButton = pane.findChild<QPushButton *>(QStringLiteral("plot.detach"));
    QVERIFY(combo != nullptr);
    QVERIFY(attachButton != nullptr);
    QVERIFY(detachButton != nullptr);
    const int index = combo->findData(QStringLiteral("serial|") + sessionId);
    QVERIFY(index >= 0);
    combo->setCurrentIndex(index);
    attachButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(pane.findChild<PlotChart *>()->series(0)->size() > 0, 4000);

    detachButton->click();
    QTest::qWait(200);
    bool stillOpen = false;
    for (const egt::serial::SessionSnapshot &snapshot : serial.sessions()) {
        if (snapshot.id == sessionId
            && snapshot.state == egt::serial::SessionState::Open) {
            stillOpen = true;
        }
    }
    QVERIFY(stillOpen);
    serial.closeSession(sessionId);
    pane.shutdown();
    serial.shutdown();
}

void TestPlot::serialViewHighlightsTheRecordNearestATimestamp()
{
    egt::serial::SerialSessionView view(
        QStringLiteral("s1"), egt::serial::SerialConfig{QStringLiteral("sim://sensor")},
        egt::serial::FramingMode::Line, [](egt::serial::FramingMode) {},
        [](const QByteArray &) {}, []() {}, [](bool) {}, nullptr);
    QList<egt::serial::StreamRecord> records;
    for (int i = 0; i < 10; ++i) {
        egt::serial::StreamRecord record;
        record.sessionId = QStringLiteral("s1");
        record.direction = egt::serial::Direction::Rx;
        record.kind = egt::serial::RecordKind::Line;
        record.timestampNs = (i + 1) * 1000;
        record.text = QStringLiteral("line %1\n").arg(i);
        records.append(record);
    }
    view.appendRecords(records);
    auto *edit = view.findChild<QPlainTextEdit *>();
    QVERIFY(edit != nullptr);
    QVERIFY(view.highlightAt(5500));
    QCOMPARE(edit->textCursor().block().text(), QStringLiteral("line 4"));
    QCOMPARE(edit->extraSelections().size(), 1);
    view.clearHighlight();
    QVERIFY(edit->extraSelections().isEmpty());
}

void TestPlot::chartEmitsTheNearestCurveOnHover()
{
    PlotChart chart;
    chart.resize(600, 300);
    chart.setSeriesCount(1);
    std::vector<PlotPoint> points;
    for (int i = 0; i <= 100; ++i) {
        points.push_back({static_cast<double>(i), 0.0});
    }
    chart.series(0)->append(points.data(), static_cast<qsizetype>(points.size()));
    chart.resetView();
    chart.show();
    QCoreApplication::processEvents();
    QSignalSpy spy(&chart, &PlotChart::hovered);
    QTest::mouseMove(&chart, QPoint(chart.width() / 2, chart.height() / 2));
    QVERIFY(spy.count() > 0);
    const QList<QVariant> args = spy.last();
    QCOMPARE(args.at(0).toInt(), 0);
    QVERIFY(args.at(3).toBool());
}

void TestPlot::paneForwardsAHoverToTheSerialHighlighter()
{
    QTemporaryDir dir;
    egt::serial::SerialService serial(dir.path());
    QString error;
    const QString sessionId = serial.openSession(
        egt::SourceOpenRequest{QStringLiteral("sim://sensor"), 115200, false}, &error);
    QVERIFY2(!sessionId.isEmpty(), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        serial.sessions().size() == 1
            && serial.sessions().first().state == egt::serial::SessionState::Open,
        3000);

    PlotPane pane(&serial, nullptr, nullptr);
    pane.resize(900, 600);
    pane.show();
    RecordingHighlighter highlighter;
    pane.setRecordHighlighter(&highlighter);
    auto *combo = pane.findChild<QComboBox *>(QStringLiteral("plot.source"));
    auto *attachButton = pane.findChild<QPushButton *>(QStringLiteral("plot.attach"));
    auto *chart = pane.findChild<PlotChart *>();
    QVERIFY(combo != nullptr);
    QVERIFY(attachButton != nullptr);
    QVERIFY(chart != nullptr);
    const int index = combo->findData(QStringLiteral("serial|") + sessionId);
    QVERIFY(index >= 0);
    combo->setCurrentIndex(index);
    attachButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(chart->series(0)->size() > 0, 4000);

    chart->setXRange(0.0, 2.0);
    QTRY_VERIFY_WITH_TIMEOUT(chart->series(0)->valueAt(0.4).has, 4000);
    chart->grab();
    const SeriesValueAtX value = chart->series(0)->valueAt(0.4);
    const QRectF view = chart->xRange();
    const QRect plot(40, 12, chart->width() - 48, chart->height() - 38);
    const int mouseX = static_cast<int>(
        plot.left() + (0.4 - view.left()) / view.width() * plot.width());
    const int mouseY = static_cast<int>(
        plot.bottom() - (value.y - view.top()) / view.height() * plot.height());
    QTest::mouseMove(chart, QPoint(mouseX, mouseY));
    QTRY_VERIFY_WITH_TIMEOUT(highlighter.timestamp > 0, 2000);
    QCOMPARE(highlighter.session, sessionId);

    serial.closeSession(sessionId);
    pane.shutdown();
    serial.shutdown();
}

void TestPlot::serialViewPausesOnlyTheDisplay()
{
    egt::serial::SerialSessionView view(
        QStringLiteral("s1"), egt::serial::SerialConfig{QStringLiteral("sim://sensor")},
        egt::serial::FramingMode::Line, [](egt::serial::FramingMode) {},
        [](const QByteArray &) {}, []() {}, [](bool) {}, nullptr);
    auto *pause = view.findChild<QPushButton *>(QStringLiteral("serial.pause"));
    auto *edit = view.findChild<QPlainTextEdit *>();
    QVERIFY(pause != nullptr);
    QVERIFY(edit != nullptr);

    auto makeRecord = [](int index) {
        egt::serial::StreamRecord record;
        record.sessionId = QStringLiteral("s1");
        record.direction = egt::serial::Direction::Rx;
        record.kind = egt::serial::RecordKind::Line;
        record.timestampNs = (index + 1) * 1000;
        record.text = QStringLiteral("line %1\n").arg(index);
        return record;
    };
    bool lastCallback = false;
    int callbackCount = 0;
    view.setPauseCallback([&](bool paused) {
        lastCallback = paused;
        ++callbackCount;
    });
    view.appendRecords({makeRecord(0)});
    QVERIFY(edit->toPlainText().contains(QStringLiteral("line 0")));

    pause->click();
    QVERIFY(view.isPaused());
    QVERIFY(lastCallback);
    QCOMPARE(callbackCount, 1);
    QCOMPARE(pause->text(), QStringLiteral("继续"));
    view.appendRecords({makeRecord(1), makeRecord(2), makeRecord(3)});
    QVERIFY(!edit->toPlainText().contains(QStringLiteral("line 1")));
    QVERIFY(edit->toPlainText().contains(QStringLiteral("显示已暂停")));

    pause->click();
    QVERIFY(!view.isPaused());
    QVERIFY(!lastCallback);
    QCOMPARE(callbackCount, 2);
    QCOMPARE(pause->text(), QStringLiteral("暂停"));
    QVERIFY(edit->toPlainText().contains(QStringLiteral("已补显示暂停期间")));
    QVERIFY(edit->toPlainText().contains(QStringLiteral("line 0")));
    QVERIFY(edit->toPlainText().contains(QStringLiteral("line 1")));
    QVERIFY(edit->toPlainText().contains(QStringLiteral("line 2")));
    QVERIFY(edit->toPlainText().contains(QStringLiteral("line 3")));
    view.appendRecords({makeRecord(4)});
    QVERIFY(edit->toPlainText().contains(QStringLiteral("line 4")));
}

void TestPlot::serialViewKeepsTextAfterTheSessionCloses()
{
    egt::serial::SerialSessionView view(
        QStringLiteral("s1"), egt::serial::SerialConfig{QStringLiteral("sim://sensor")},
        egt::serial::FramingMode::Line, [](egt::serial::FramingMode) {},
        [](const QByteArray &) {}, []() {}, [](bool) {}, nullptr);
    QList<egt::serial::StreamRecord> records;
    for (int i = 0; i < 3; ++i) {
        egt::serial::StreamRecord record;
        record.sessionId = QStringLiteral("s1");
        record.direction = egt::serial::Direction::Rx;
        record.kind = egt::serial::RecordKind::Line;
        record.timestampNs = (i + 1) * 1000;
        record.text = QStringLiteral("kept %1\n").arg(i);
        records.append(record);
    }
    view.appendRecords(records);
    egt::serial::SessionSnapshot snapshot;
    snapshot.id = QStringLiteral("s1");
    snapshot.config = egt::serial::SerialConfig{QStringLiteral("sim://sensor")};
    snapshot.state = egt::serial::SessionState::Closed;
    view.applySnapshot(snapshot);

    auto *edit = view.findChild<QPlainTextEdit *>();
    auto *close = view.findChild<QPushButton *>(QStringLiteral("serial.close"));
    auto *pause = view.findChild<QPushButton *>(QStringLiteral("serial.pause"));
    QVERIFY(edit != nullptr);
    QVERIFY(close != nullptr);
    QVERIFY(pause != nullptr);
    QVERIFY(edit->toPlainText().contains(QStringLiteral("kept 2")));
    QCOMPARE(close->text(), QStringLiteral("关闭面板"));
    QVERIFY(!pause->isEnabled());
    // The retained records keep their anchors, so hovering the old curve can
    // still reveal them after the port is closed.
    QVERIFY(view.highlightAt(2500));
    QCOMPARE(edit->textCursor().block().text(), QStringLiteral("kept 1"));
}

void TestPlot::serialViewKeepsAnchorsCorrectAsLaterBatchesArrive()
{
    egt::serial::SerialSessionView view(
        QStringLiteral("s1"), egt::serial::SerialConfig{QStringLiteral("sim://sensor")},
        egt::serial::FramingMode::Line, [](egt::serial::FramingMode) {},
        [](const QByteArray &) {}, []() {}, [](bool) {}, nullptr);
    auto *edit = view.findChild<QPlainTextEdit *>();
    QVERIFY(edit != nullptr);
    auto makeRecord = [](int index) {
        egt::serial::StreamRecord record;
        record.sessionId = QStringLiteral("s1");
        record.direction = egt::serial::Direction::Rx;
        record.kind = egt::serial::RecordKind::Line;
        record.timestampNs = (index + 1) * 1000;
        record.text = QStringLiteral("stream %1\n").arg(index);
        return record;
    };
    view.appendRecords({makeRecord(0)});
    view.appendRecords({makeRecord(1)});
    QVERIFY(view.highlightAt(2000));
    QCOMPARE(edit->textCursor().block().text(), QStringLiteral("stream 1"));

    // New batches append after the anchor. Old distance-from-end bookkeeping
    // pointed at the newer lines; absolute block numbers must not move.
    view.appendRecords({makeRecord(2), makeRecord(3), makeRecord(4)});
    QVERIFY(view.highlightAt(2000));
    QCOMPARE(edit->textCursor().block().text(), QStringLiteral("stream 1"));
    QVERIFY(view.highlightAt(5000));
    QCOMPARE(edit->textCursor().block().text(), QStringLiteral("stream 4"));
}

void TestPlot::serialViewShiftsAnchorsWhenOldBlocksEvict()
{
    egt::serial::SerialSessionView view(
        QStringLiteral("s1"), egt::serial::SerialConfig{QStringLiteral("sim://sensor")},
        egt::serial::FramingMode::Line, [](egt::serial::FramingMode) {},
        [](const QByteArray &) {}, []() {}, [](bool) {}, nullptr);
    auto *edit = view.findChild<QPlainTextEdit *>();
    QVERIFY(edit != nullptr);
    auto makeRecord = [](int index) {
        egt::serial::StreamRecord record;
        record.sessionId = QStringLiteral("s1");
        record.direction = egt::serial::Direction::Rx;
        record.kind = egt::serial::RecordKind::Line;
        record.timestampNs = static_cast<qint64>(index + 1) * 1000;
        record.text = QStringLiteral("evt %1\n").arg(index);
        return record;
    };
    constexpr int kCount = 20100;
    for (int start = 0; start < kCount; start += 500) {
        QList<egt::serial::StreamRecord> batch;
        const int end = std::min(kCount, start + 500);
        for (int index = start; index < end; ++index) {
            batch.append(makeRecord(index));
        }
        view.appendRecords(batch);
    }
    QCOMPARE(edit->blockCount(), 20000);
    // 20100 lines were inserted, so 100 old blocks were evicted. A retained
    // record's absolute block number must shift by exactly that amount.
    QVERIFY(view.highlightAt(19001 * 1000));
    QCOMPARE(edit->textCursor().block().text(), QStringLiteral("evt 19000"));
}

void TestPlot::paneFreezesWhenItsSerialSessionIsPaused()
{
    QTemporaryDir dir;
    egt::serial::SerialService serial(dir.path());
    QString error;
    const QString sessionId = serial.openSession(
        egt::SourceOpenRequest{QStringLiteral("sim://sensor"), 115200, false}, &error);
    QVERIFY2(!sessionId.isEmpty(), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        serial.sessions().size() == 1
            && serial.sessions().first().state == egt::serial::SessionState::Open,
        3000);

    PlotPane pane(&serial, nullptr, nullptr);
    TestPauseController pause;
    pane.setPauseController(&pause);
    pane.resize(900, 600);
    pane.show();
    auto *combo = pane.findChild<QComboBox *>(QStringLiteral("plot.source"));
    auto *attachButton = pane.findChild<QPushButton *>(QStringLiteral("plot.attach"));
    auto *chart = pane.findChild<PlotChart *>();
    QVERIFY(combo != nullptr);
    QVERIFY(attachButton != nullptr);
    QVERIFY(chart != nullptr);
    const int index = combo->findData(QStringLiteral("serial|") + sessionId);
    QVERIFY(index >= 0);
    combo->setCurrentIndex(index);
    attachButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(chart->series(0)->size() > 0, 4000);
    QVERIFY(chart->isFollowingLatest());

    pause.setPaused(sessionId, true);
    QVERIFY(!chart->isFollowingLatest());
    QTest::qWait(120);
    const qsizetype frozen = chart->series(0)->size();
    const QRectF frozenView = chart->xRange();
    QTest::qWait(500);
    // The visible view is frozen, but data keeps accumulating for the
    // backfill that happens when the pause ends.
    QVERIFY(chart->series(0)->size() > frozen);
    QCOMPARE(chart->xRange().left(), frozenView.left());
    QCOMPARE(chart->xRange().right(), frozenView.right());

    pause.setPaused(sessionId, false);
    QVERIFY(chart->isFollowingLatest());
    QTRY_VERIFY_WITH_TIMEOUT(chart->xRange().right() > frozenView.right(), 4000);

    serial.closeSession(sessionId);
    pane.shutdown();
    serial.shutdown();
}

QTEST_MAIN(TestPlot)
#include "tst_plot.moc"
