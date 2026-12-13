#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "tools/bus/application/Api.h"
#include "tools/bus/application/BusService.h"
#include "tools/bus/application/Messages.h"
#include "tools/bus/application/Ports.h"
#include "tools/bus/application/Types.h"
#include "tools/bus/domain/Capture.h"
#include "tools/bus/domain/Csv.h"
#include "tools/bus/domain/DecodeConfig.h"
#include "tools/bus/domain/Decoder.h"
#include "tools/bus/domain/Event.h"
#include "tools/bus/domain/I2cDecoder.h"
#include "tools/bus/domain/SpiDecoder.h"
#include "tools/bus/domain/UartDecoder.h"
#include "tools/bus/infrastructure/CsvFileReader.h"
#include "tools/bus/module.h"
#include "tools/bus/presentation/BusBridge.h"
#include "tools/bus/presentation/BusPane.h"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

using namespace egt::bus;

namespace {

QVector<quint8> levels(std::initializer_list<int> values)
{
    QVector<quint8> out;
    out.reserve(int(values.size()));
    for (int value : values) {
        out.append(quint8(value));
    }
    return out;
}

int countKind(const DecodeResult &result, const char *kind)
{
    int count = 0;
    for (const BusEvent &event : result.events) {
        if (event.kind == QLatin1String(kind)) {
            ++count;
        }
    }
    return count;
}

const BusEvent *firstKind(const DecodeResult &result, const char *kind)
{
    for (const BusEvent &event : result.events) {
        if (event.kind == QLatin1String(kind)) {
            return &event;
        }
    }
    return nullptr;
}

int resultErrors(const DecodeResult &result)
{
    int count = 0;
    for (const BusEvent &event : result.events) {
        if (event.error) {
            ++count;
        }
    }
    return count;
}

UartConfig uartConfig(const QString &channel = QStringLiteral("CH0"), int baud = 1000,
                      int dataBits = 8, UartParity parity = UartParity::None, int stopBits = 1)
{
    UartConfig config;
    config.channel = channel;
    config.baud = baud;
    config.dataBits = dataBits;
    config.parity = parity;
    config.stopBits = stopBits;
    return config;
}

BusDecodeConfig uartRequest(const UartConfig &uart)
{
    BusDecodeConfig config;
    config.protocol = BusProtocol::Uart;
    config.uart = uart;
    return config;
}

/// Builds a capture row by row; a refused row is kept in error().
class CaptureBuilder {
public:
    explicit CaptureBuilder(QStringList names) : m_capture(std::move(names)) {}

    void row(double time, const QVector<quint8> &values)
    {
        QString error;
        if (!m_capture.appendRow(time, values, &error) && m_error.isEmpty()) {
            m_error = error;
        }
    }

    const QString &error() const { return m_error; }
    Capture take() { return std::move(m_capture); }

private:
    Capture m_capture;
    QString m_error;
};

/// Single-channel UART waveform generator. Rows are kept so the same bytes
/// can also be written as a CSV and parsed back by the service test.
class UartWave {
public:
    UartWave(int baud, const UartConfig &config) : m_config(config), m_bit(1.0 / baud) {}

    void frame(quint8 value, bool breakParity = false, bool breakStop = false)
    {
        const int parityBits = m_config.parity == UartParity::None ? 0 : 1;
        const double start = m_time + m_bit; // falling edge of the start bit
        add(m_time, 1); // idle
        add(start, 0); // start
        for (int bit = 0; bit < m_config.dataBits; ++bit) {
            add(start + (1 + bit) * m_bit, quint8((value >> bit) & 1));
        }
        if (parityBits != 0) {
            int ones = 0;
            for (int bit = 0; bit < m_config.dataBits; ++bit) {
                ones += (value >> bit) & 1;
            }
            quint8 parity = m_config.parity == UartParity::Even ? quint8(ones % 2)
                                                                : quint8((ones % 2) == 0 ? 1 : 0);
            if (breakParity) {
                parity ^= 1;
            }
            add(start + (1 + m_config.dataBits) * m_bit, parity);
        }
        add(start + (1 + m_config.dataBits + parityBits) * m_bit, breakStop ? 0 : 1);
        if (m_config.stopBits == 2) {
            add(start + (2 + m_config.dataBits + parityBits) * m_bit, 1);
        }
        m_time = start + (1 + m_config.dataBits + parityBits + m_config.stopBits) * m_bit;
        add(m_time + m_bit * 0.5, 1); // idle gap
        m_time += m_bit * 2;
    }

    QString csv() const
    {
        QString out = QStringLiteral("Time, CH0\n");
        for (const auto &row_ : m_rows) {
            out += QString::number(row_.first, 'f', 9) + QStringLiteral(",")
                + QString::number(row_.second) + QStringLiteral("\n");
        }
        return out;
    }

    const QString &error() const { return m_error; }

    Capture take() { return std::move(m_capture); }

private:
    void add(double time, quint8 level)
    {
        m_rows.append(qMakePair(time, level));
        QString error;
        if (!m_capture.appendRow(time, levels({int(level)}), &error) && m_error.isEmpty()) {
            m_error = error;
        }
    }

    UartConfig m_config;
    double m_bit = 0.001;
    double m_time = 0.0;
    Capture m_capture{QStringList{QStringLiteral("CH0")}};
    QVector<QPair<double, quint8>> m_rows;
    QString m_error;
};

/// SDA/SCL waveform generator for a 7-bit I2C bus.
class I2cWave {
public:
    I2cWave() : m_capture(QStringList{QStringLiteral("SCL"), QStringLiteral("SDA")})
    {
        add(0.0, 1, 1);
    }

    void start()
    {
        add(m_time + m_half, 1, 0);
        m_time += m_half;
        m_sda = 0;
        m_time += m_half;
    }

    void byte(quint8 value, bool ack)
    {
        for (int bit = 7; bit >= 0; --bit) {
            bitLevel((value >> bit) & 1);
        }
        bitLevel(ack ? 0 : 1);
    }

    void repeatedStart()
    {
        add(m_time, 0, 1); // SDA high while SCL low
        m_sda = 1;
        m_time += m_half;
        add(m_time, 1, 1); // SCL high
        m_time += m_half;
        add(m_time, 1, 0); // START
        m_sda = 0;
        m_time += m_half;
    }

    void stop()
    {
        add(m_time, 0, 0); // SDA low while SCL low
        m_sda = 0;
        m_time += m_half;
        add(m_time, 1, 0); // SCL high
        m_time += m_half;
        add(m_time, 1, 1); // STOP
        m_sda = 1;
        m_time += m_half;
    }

    const QString &error() const { return m_error; }

    Capture take() { return std::move(m_capture); }

private:
    void bitLevel(int value)
    {
        add(m_time, 0, m_sda); // SCL low, keep SDA
        m_time += m_half;
        add(m_time, 0, quint8(value)); // SDA changes while SCL is low
        m_sda = quint8(value);
        m_time += m_half;
        add(m_time, 1, quint8(value)); // SCL rise: sample point
        m_time += m_half;
        add(m_time, 0, quint8(value)); // SCL fall
        m_time += m_half;
    }

    void add(double time, quint8 scl, quint8 sda)
    {
        QString error;
        if (!m_capture.appendRow(time, levels({int(scl), int(sda)}), &error)
            && m_error.isEmpty()) {
            m_error = error;
        }
    }

    Capture m_capture;
    double m_half = 1e-6;
    double m_time = 0.0;
    quint8 m_sda = 1;
    QString m_error;
};

/// SCLK/MOSI/MISO/CS waveform generator; CS is active low and starts high.
class SpiWave {
public:
    explicit SpiWave(int mode)
        : m_capture(QStringList{QStringLiteral("SCLK"), QStringLiteral("MOSI"),
                                QStringLiteral("MISO"), QStringLiteral("CS")})
        , m_cpol(quint8((mode >> 1) & 1))
        , m_cpha(mode & 1)
    {
        add(0.0, m_cpol, 0, 0, 1);
    }

    void begin()
    {
        add(m_time, m_cpol, 0, 0, 0);
    }

    void end()
    {
        m_time += m_half;
        add(m_time, m_cpol, 0, 0, 1);
        m_time += m_half;
    }

    void word(quint32 mosi, quint32 miso, int bits, bool msb)
    {
        for (int index = 0; index < bits; ++index) {
            const int position = msb ? bits - 1 - index : index;
            const quint8 mosiBit = quint8((mosi >> position) & 1);
            const quint8 misoBit = quint8((miso >> position) & 1);
            add(m_time, m_cpol, mosiBit, misoBit, 0); // data setup while idle
            m_time += m_half;
            add(m_time, quint8(!m_cpol), mosiBit, misoBit, 0); // leading edge
            m_time += m_half;
            add(m_time, m_cpol, mosiBit, misoBit, 0); // trailing edge
            m_time += m_half;
        }
    }

    void bits(quint32 mosi, int count, bool msb = true)
    {
        for (int index = 0; index < count; ++index) {
            const int position = msb ? 7 - index : index;
            const quint8 mosiBit = quint8((mosi >> position) & 1);
            add(m_time, m_cpol, mosiBit, 0, 0);
            m_time += m_half;
            add(m_time, quint8(!m_cpol), mosiBit, 0, 0);
            m_time += m_half;
            add(m_time, m_cpol, mosiBit, 0, 0);
            m_time += m_half;
        }
    }

    const QString &error() const { return m_error; }

    Capture take() { return std::move(m_capture); }

private:
    void add(double time, quint8 sclk, quint8 mosi, quint8 miso, quint8 cs)
    {
        QString error;
        if (!m_capture.appendRow(time, levels({int(sclk), int(mosi), int(miso), int(cs)}),
                                 &error)
            && m_error.isEmpty()) {
            m_error = error;
        }
    }

    Capture m_capture;
    quint8 m_cpol = 0;
    int m_cpha = 0;
    double m_half = 1e-7;
    double m_time = 0.0;
    QString m_error;
};

SpiConfig spiConfig(int mode, int bits = 8,
                    SpiBitOrder order = SpiBitOrder::MsbFirst)
{
    SpiConfig config;
    config.sclk = QStringLiteral("SCLK");
    config.mosi = QStringLiteral("MOSI");
    config.miso = QStringLiteral("MISO");
    config.cs = QStringLiteral("CS");
    config.cpol = (mode >> 1) & 1;
    config.cpha = mode & 1;
    config.bits = bits;
    config.bitOrder = order;
    return config;
}

class FakeReader final : public IBusFileReader {
public:
    QByteArray read(const QString &path) override
    {
        paths.append(path);
        if (fail) {
            throw BusFileError(errorMessage);
        }
        return data;
    }

    QByteArray data;
    QString errorMessage;
    bool fail = false;
    QStringList paths;
};

class CapturingListener final : public IBusListener {
public:
    void onSnapshot(const BusSnapshotPtr &snapshot) override
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        m_last = snapshot;
        ++m_count;
    }

    BusSnapshotPtr last() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return m_last;
    }

    int count() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return m_count;
    }

private:
    mutable QMutex m_mutex;
    BusSnapshotPtr m_last;
    int m_count = 0;
};

bool waitForSnapshot(const BusService &service,
                     const std::function<bool(const BusSnapshotPtr &)> &predicate,
                     int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate(service.snapshot())) {
            return true;
        }
        QTest::qWait(5);
    }
    return false;
}

class FakeApi final : public IBusApi {
public:
    bool loadFile(const QString &path, QString *error) override
    {
        Q_UNUSED(error);
        loads.append(path);
        return loadResult;
    }

    bool decode(const BusDecodeConfig &config, QString *error) override
    {
        Q_UNUSED(error);
        decodes.append(config);
        return decodeResult;
    }

    BusSnapshotPtr snapshot() const override { return m_snapshot; }
    void subscribe(IBusListener *listener) override { listeners.append(listener); }
    void unsubscribe(IBusListener *listener) override { listeners.removeAll(listener); }
    void shutdown(double) override {}

    void setSnapshot(const BusSnapshot &snapshot)
    {
        m_snapshot = std::make_shared<const BusSnapshot>(snapshot);
    }

    QStringList loads;
    QVector<BusDecodeConfig> decodes;
    QList<IBusListener *> listeners;
    bool loadResult = true;
    bool decodeResult = true;

private:
    BusSnapshotPtr m_snapshot;
};

class FakeHost final : public egt::IToolHost {
public:
    struct Pane {
        QString id;
        QString title;
        egt::PaneSpec spec;
    };

    void addPane(const egt::PaneSpec &pane) override
    {
        panes.append(Pane{pane.id, pane.title, pane});
    }

    void removePane(const QString &id) override { removed.append(id); }
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &) override {}
    QString workspace() const override { return workspacePath; }
    egt::ServiceRegistry &services() override { return registry; }

    QVector<Pane> panes;
    QStringList removed;
    QStringList errors;
    QString workspacePath;
    egt::ServiceRegistry registry;
};

BusSnapshot makeSnapshot(BusProtocol protocol, QVector<BusEvent> events,
                         QStringList channels = {QStringLiteral("CH0")})
{
    BusSnapshot snapshot;
    snapshot.revision = 1;
    snapshot.state = BusState::Ready;
    snapshot.path = QStringLiteral("/tmp/capture.csv");
    snapshot.channelNames = std::move(channels);
    snapshot.rows = 10;
    snapshot.transitions = 6;
    snapshot.endTime = 0.001;
    snapshot.protocol = protocol;
    snapshot.events = std::move(events);
    snapshot.totalEvents = int(snapshot.events.size());
    snapshot.stats.events = int(snapshot.events.size());
    for (const BusEvent &event : snapshot.events) {
        if (event.error) {
            ++snapshot.stats.errors;
        }
    }
    return snapshot;
}

BusEvent makeEvent(double time, BusProtocol protocol, const QString &kind,
                   const QString &summary, bool error = false,
                   const QString &detail = QStringLiteral("detail"))
{
    BusEvent event;
    event.time = time;
    event.protocol = protocol;
    event.kind = kind;
    event.summary = summary;
    event.detail = detail;
    event.error = error;
    return event;
}

} // namespace

class TestBus : public QObject {
    Q_OBJECT

private slots:
    void captureLevelLookupAndEdges();
    void captureEqualTimestampReplaces();
    void csvParsesCommonHeaders();
    void csvAcceptsBomCommentsQuotesAndCrLf();
    void csvRejectsNonMonotonicTime();
    void csvRejectsUnknownLevelAndWrongCellCount();
    void csvRejectsHeaderProblems();
    void csvEnforcesRowTransitionAndSizeCaps();
    void csvFileReaderEnforcesSizeLimit();
    void uartDecodesBytes();
    void uartReportsParityError();
    void uartReportsFramingError();
    void uartSupportsSevenEOddTwo();
    void uartTruncatedFrameIsError();
    void i2cWriteTransaction();
    void i2cReadAndNack();
    void i2cRepeatedStart();
    void i2cPartialTransactionIsError();
    void spiMode0CsFramesWords();
    void spiMode3BothLines();
    void spiWithoutCsGroupsByBitCount();
    void spiCsMidWordAndLsbOrder();
    void spiTwelveBitWords();
    void decodeRejectsInvalidConfig();
    void serviceLoadsAndDecodes();
    void serviceReportsMissingFileAndDecodeBeforeLoad();
    void bridgeBoundedQueue();
    void paneRendersSnapshot();
    void paneLoadsAndDecodesWithSettings();
    void paneRejectsInvalidConfig();
    void paneExportsCsv();
    void moduleIdentityAndActivation();
};

void TestBus::captureLevelLookupAndEdges()
{
    Capture capture(QStringList{QStringLiteral("CH0"), QStringLiteral("CH1")});
    QString error;
    QVERIFY2(capture.appendRow(0.0, levels({1, 0}), &error), qPrintable(error));
    QVERIFY2(capture.appendRow(1.0, levels({0, 1}), &error), qPrintable(error));
    QVERIFY2(capture.appendRow(2.0, levels({0, 0}), &error), qPrintable(error));

    QCOMPARE(capture.channelCount(), 2);
    QCOMPARE(capture.rowCount(), 3);
    QCOMPARE(capture.transitionTotal(), 5);
    QCOMPARE(capture.transitionCount(0), 2);
    QCOMPARE(capture.transitionCount(1), 3);
    QCOMPARE(capture.startTime(), 0.0);
    QCOMPARE(capture.endTime(), 2.0);

    QCOMPARE(capture.transitionAt(0, 0).time, 0.0);
    QCOMPARE(capture.transitionAt(0, 0).level, quint8(1));
    QCOMPARE(capture.transitionAt(0, 1).time, 1.0);
    QCOMPARE(capture.transitionAt(0, 1).level, quint8(0));
    QCOMPARE(capture.levelAt(0, 0.5), quint8(1));
    QCOMPARE(capture.levelAt(0, 1.0), quint8(0));
    QCOMPARE(capture.levelAt(1, 0.5), quint8(0));
    QCOMPARE(capture.levelAt(1, 1.5), quint8(1));
    QCOMPARE(capture.levelAt(1, 2.0), quint8(0));
    QCOMPARE(capture.transitionAt(1, 2).time, 2.0);
    QCOMPARE(capture.levelBefore(0, 1.0), quint8(1));
    QCOMPARE(capture.levelBefore(1, 1.0), quint8(0));
    QCOMPARE(capture.lowerBound(0, 1.0), 1);
    QCOMPARE(capture.lowerBound(0, 3.0), 2);
    QCOMPARE(capture.channelIndex(QStringLiteral("ch1")), 1);
    QCOMPARE(capture.channelIndex(QStringLiteral("nope")), -1);

    QVERIFY(!capture.appendRow(0.5, levels({1, 1}), &error));
    QVERIFY(error.contains(QStringLiteral("单调")));
    QVERIFY(!capture.appendRow(3.0, levels({1}), &error));
    QVERIFY(error.contains(QStringLiteral("列")));
}

void TestBus::captureEqualTimestampReplaces()
{
    Capture capture(QStringList{QStringLiteral("CH0")});
    QString error;
    QVERIFY2(capture.appendRow(0.0, levels({0}), &error), qPrintable(error));
    QVERIFY2(capture.appendRow(1.0, levels({1}), &error), qPrintable(error));
    QVERIFY2(capture.appendRow(1.0, levels({0}), &error), qPrintable(error));
    QCOMPARE(capture.rowCount(), 3);
    QCOMPARE(capture.transitionCount(0), 2);
    QCOMPARE(capture.transitionAt(0, 1).time, 1.0);
    QCOMPARE(capture.transitionAt(0, 1).level, quint8(0));
    QCOMPARE(capture.levelAt(0, 1.0), quint8(0));
}

void TestBus::csvParsesCommonHeaders()
{
    CsvParseResult parsed = parseCaptureCsv(
        QByteArray("Time, CH0, CH1\n0.0, 0, 1\n0.001, 1, 1\n0.002, 1, 0\n"));
    QVERIFY2(parsed.ok, qPrintable(parsed.error));
    QCOMPARE(parsed.capture.channelNames(),
             QStringList({QStringLiteral("CH0"), QStringLiteral("CH1")}));
    QCOMPARE(parsed.capture.rowCount(), 3);
    QCOMPARE(parsed.capture.transitionCount(0), 2);
    QCOMPARE(parsed.capture.transitionCount(1), 2);
    QCOMPARE(parsed.capture.endTime(), 0.002);
    QCOMPARE(parsed.warnings.size(), 0);

    CsvParseResult lower =
        parseCaptureCsv(QByteArray("time,ch0,ch1\n0,1,0\n1,0,0\n"));
    QVERIFY2(lower.ok, qPrintable(lower.error));
    QCOMPARE(lower.capture.channelNames(),
             QStringList({QStringLiteral("ch0"), QStringLiteral("ch1")}));
    QCOMPARE(lower.capture.levelAt(0, 0.5), quint8(1));
    QCOMPARE(lower.capture.levelAt(0, 1.0), quint8(0));
}

void TestBus::csvAcceptsBomCommentsQuotesAndCrLf()
{
    QByteArray csv = "\xEF\xBB\xBF# exported by analyzer\r\n"
                     "Time [s],\"CH0\",CH1\r\n"
                     "\r\n"
                     "0.0,0.0,1.0\r\n"
                     "// note\r\n"
                     "; comment\r\n"
                     "0.5,1,0\r\n";
    CsvParseResult parsed = parseCaptureCsv(csv);
    QVERIFY2(parsed.ok, qPrintable(parsed.error));
    QCOMPARE(parsed.capture.rowCount(), 2);
    QCOMPARE(parsed.capture.channelNames(),
             QStringList({QStringLiteral("CH0"), QStringLiteral("CH1")}));
    QCOMPARE(parsed.capture.levelAt(0, 0.25), quint8(0));
    QCOMPARE(parsed.capture.levelAt(0, 0.5), quint8(1));
    QCOMPARE(parsed.capture.levelAt(1, 0.5), quint8(0));
}

void TestBus::csvRejectsNonMonotonicTime()
{
    CsvParseResult parsed =
        parseCaptureCsv(QByteArray("Time,CH0\n0.0,0\n0.5,1\n0.4,0\n"));
    QVERIFY(!parsed.ok);
    QVERIFY2(parsed.error.contains(QStringLiteral("单调")), qPrintable(parsed.error));
    QVERIFY2(parsed.error.contains(QStringLiteral("第 4 行")), qPrintable(parsed.error));
}

void TestBus::csvRejectsUnknownLevelAndWrongCellCount()
{
    CsvParseResult level = parseCaptureCsv(QByteArray("Time,CH0\n0.0,2\n"));
    QVERIFY(!level.ok);
    QVERIFY2(level.error.contains(QStringLiteral("不是 0/1")), qPrintable(level.error));

    CsvParseResult cells = parseCaptureCsv(QByteArray("Time,CH0,CH1\n0.0,1\n"));
    QVERIFY(!cells.ok);
    QVERIFY2(cells.error.contains(QStringLiteral("列")), qPrintable(cells.error));

    CsvParseResult time = parseCaptureCsv(QByteArray("Time,CH0\nabc,1\n"));
    QVERIFY(!time.ok);
    QVERIFY2(time.error.contains(QStringLiteral("有效数字")), qPrintable(time.error));
}

void TestBus::csvRejectsHeaderProblems()
{
    CsvParseResult empty = parseCaptureCsv(QByteArray());
    QVERIFY(!empty.ok);

    CsvParseResult noHeader = parseCaptureCsv(QByteArray("Voltage,CH0\n0.0,1\n"));
    QVERIFY(!noHeader.ok);
    QVERIFY2(noHeader.error.contains(QStringLiteral("时间列")), qPrintable(noHeader.error));

    CsvParseResult duplicate =
        parseCaptureCsv(QByteArray("Time,CH0,ch0\n0.0,1,0\n"));
    QVERIFY(!duplicate.ok);
    QVERIFY2(duplicate.error.contains(QStringLiteral("重复")), qPrintable(duplicate.error));

    CsvParseResult onlyTime = parseCaptureCsv(QByteArray("Time\n0.0\n"));
    QVERIFY(!onlyTime.ok);
    QVERIFY2(onlyTime.error.contains(QStringLiteral("没有通道")), qPrintable(onlyTime.error));

    CsvLimits limits;
    limits.maxChannels = 2;
    CsvParseResult tooMany =
        parseCaptureCsv(QByteArray("Time,CH0,CH1,CH2\n0.0,0,0,0\n"), limits);
    QVERIFY(!tooMany.ok);
    QVERIFY2(tooMany.error.contains(QStringLiteral("上限")), qPrintable(tooMany.error));

    CsvParseResult headerOnly = parseCaptureCsv(QByteArray("Time,CH0\n"));
    QVERIFY(headerOnly.ok);
    QCOMPARE(headerOnly.capture.rowCount(), 0);
    QCOMPARE(headerOnly.warnings.size(), 1);
}

void TestBus::csvEnforcesRowTransitionAndSizeCaps()
{
    CsvLimits rows;
    rows.maxRows = 2;
    CsvParseResult rowResult =
        parseCaptureCsv(QByteArray("Time,CH0\n0.0,0\n0.1,1\n0.2,0\n"), rows);
    QVERIFY(!rowResult.ok);
    QVERIFY2(rowResult.error.contains(QStringLiteral("行超过上限")),
             qPrintable(rowResult.error));

    CsvLimits transitions;
    transitions.maxTransitions = 2;
    CsvParseResult transitionResult = parseCaptureCsv(
        QByteArray("Time,CH0\n0.0,0\n0.1,1\n0.2,0\n"), transitions);
    QVERIFY(!transitionResult.ok);
    QVERIFY2(transitionResult.error.contains(QStringLiteral("跳变数超过上限")),
             qPrintable(transitionResult.error));

    CsvLimits bytes;
    bytes.maxBytes = 10;
    CsvParseResult sizeResult =
        parseCaptureCsv(QByteArray("Time,CH0\n0.0,0\n0.1,1\n"), bytes);
    QVERIFY(!sizeResult.ok);
    QVERIFY2(sizeResult.error.contains(QStringLiteral("超过")), qPrintable(sizeResult.error));

    CsvLimits lines;
    lines.maxLineLength = 8;
    CsvParseResult lineResult =
        parseCaptureCsv(QByteArray("Time,CH0\n0.0000001,0\n"), lines);
    QVERIFY(!lineResult.ok);
    QVERIFY2(lineResult.error.contains(QStringLiteral("行长度")), qPrintable(lineResult.error));
}

void TestBus::csvFileReaderEnforcesSizeLimit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("capture.csv"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("Time,CH0\n0.0,0\n0.1,1\n");
    file.close();

    CsvFileReader reader(8);
    bool threw = false;
    try {
        reader.read(path);
    } catch (const BusFileError &error) {
        threw = true;
        QVERIFY2(error.message().contains(QStringLiteral("上限")),
                 qPrintable(error.message()));
    }
    QVERIFY(threw);

    threw = false;
    try {
        reader.read(dir.filePath(QStringLiteral("missing.csv")));
    } catch (const BusFileError &error) {
        threw = true;
        QVERIFY2(error.message().contains(QStringLiteral("不存在")),
                 qPrintable(error.message()));
    }
    QVERIFY(threw);
}

void TestBus::uartDecodesBytes()
{
    const UartConfig config = uartConfig();
    UartWave wave(config.baud, config);
    wave.frame(0x41);
    wave.frame(0x00);
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    const DecodeResult result = decodeUart(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kUartByte), 2);
    QCOMPARE(result.stats.uartBytes, 2);
    QCOMPARE(result.stats.errors, 0);
    const BusEvent *first = firstKind(result, kinds::kUartByte);
    QVERIFY(first != nullptr);
    QVERIFY2(first->summary.contains(QStringLiteral("0x41")), qPrintable(first->summary));
    QVERIFY2(first->summary.contains(QLatin1Char('\'')), qPrintable(first->summary));
    QVERIFY2(first->detail.contains(QStringLiteral("1000 bps")), qPrintable(first->detail));
    QVERIFY(result.events.at(0).time > 0.0);
    if (result.events.size() > 1) {
        QVERIFY(result.events.at(1).time > result.events.at(0).time);
    }
}

void TestBus::uartReportsParityError()
{
    const UartConfig config = uartConfig(QStringLiteral("CH0"), 1000, 8, UartParity::Even, 1);
    UartWave wave(config.baud, config);
    wave.frame(0x03, true);
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    const DecodeResult result = decodeUart(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kUartByte), 1);
    QCOMPARE(result.stats.uartParityErrors, 1);
    QCOMPARE(result.stats.errors, 1);
    const BusEvent *event = firstKind(result, kinds::kUartByte);
    QVERIFY(event != nullptr);
    QVERIFY(event->error);
    QVERIFY2(event->detail.contains(QStringLiteral("校验错误")), qPrintable(event->detail));
}

void TestBus::uartReportsFramingError()
{
    const UartConfig config = uartConfig();
    UartWave wave(config.baud, config);
    wave.frame(0x55, false, true);
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    const DecodeResult result = decodeUart(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.stats.uartFramingErrors, 1);
    QCOMPARE(result.stats.errors, 1);
    const BusEvent *event = firstKind(result, kinds::kUartByte);
    QVERIFY(event != nullptr);
    QVERIFY(event->error);
    QVERIFY2(event->detail.contains(QStringLiteral("停止位错误")), qPrintable(event->detail));
}

void TestBus::uartSupportsSevenEOddTwo()
{
    const UartConfig config = uartConfig(QStringLiteral("CH0"), 2000, 7, UartParity::Odd, 2);
    UartWave wave(config.baud, config);
    wave.frame(0x5A);
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    const DecodeResult result = decodeUart(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kUartByte), 1);
    QCOMPARE(result.stats.errors, 0);
    const BusEvent *event = firstKind(result, kinds::kUartByte);
    QVERIFY(event != nullptr);
    QVERIFY2(event->summary.contains(QStringLiteral("0x5A")), qPrintable(event->summary));
}

void TestBus::uartTruncatedFrameIsError()
{
    CaptureBuilder builder({QStringLiteral("CH0")});
    builder.row(0.0, levels({1}));
    builder.row(0.001, levels({0}));
    builder.row(0.002, levels({1}));
    QVERIFY2(builder.error().isEmpty(), qPrintable(builder.error()));

    const UartConfig config = uartConfig();
    const DecodeResult result = decodeUart(builder.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kUartByte), 0);
    QCOMPARE(countKind(result, kinds::kUartError), 1);
    const BusEvent *event = firstKind(result, kinds::kUartError);
    QVERIFY(event != nullptr);
    QVERIFY(event->error);
    QVERIFY2(event->summary.contains(QStringLiteral("截断")), qPrintable(event->summary));
}

void TestBus::i2cWriteTransaction()
{
    I2cWave wave;
    wave.start();
    wave.byte(quint8(0x3C << 1), true);
    wave.byte(0x01, true);
    wave.byte(0x02, true);
    wave.stop();
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    I2cConfig config;
    config.scl = QStringLiteral("SCL");
    config.sda = QStringLiteral("SDA");
    const DecodeResult result = decodeI2c(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kI2cStart), 1);
    QCOMPARE(countKind(result, kinds::kI2cAddress), 1);
    QCOMPARE(countKind(result, kinds::kI2cData), 2);
    QCOMPARE(countKind(result, kinds::kI2cStop), 1);
    QCOMPARE(countKind(result, kinds::kI2cTransfer), 1);
    QCOMPARE(result.stats.i2cTransactions, 1);
    QCOMPARE(result.stats.i2cAddresses, 1);
    QCOMPARE(result.stats.i2cDataBytes, 2);
    QCOMPARE(result.stats.i2cNacks, 0);
    QCOMPARE(result.stats.errors, 0);

    const BusEvent *address = firstKind(result, kinds::kI2cAddress);
    QVERIFY(address != nullptr);
    QVERIFY2(address->summary.contains(QStringLiteral("0x3C")), qPrintable(address->summary));
    QVERIFY2(address->summary.contains(QStringLiteral("W")), qPrintable(address->summary));
    QVERIFY2(address->summary.contains(QStringLiteral("ACK")), qPrintable(address->summary));
    const BusEvent *data = firstKind(result, kinds::kI2cData);
    QVERIFY(data != nullptr);
    QVERIFY2(data->summary.contains(QStringLiteral("0x01")), qPrintable(data->summary));
}

void TestBus::i2cReadAndNack()
{
    I2cWave wave;
    wave.start();
    wave.byte(quint8((0x50 << 1) | 1), true);
    wave.byte(0xAA, true);
    wave.byte(0xBB, false);
    wave.stop();
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    I2cConfig config;
    config.scl = QStringLiteral("SCL");
    config.sda = QStringLiteral("SDA");
    const DecodeResult result = decodeI2c(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    const BusEvent *address = firstKind(result, kinds::kI2cAddress);
    QVERIFY(address != nullptr);
    QVERIFY2(address->summary.contains(QStringLiteral("0x50")), qPrintable(address->summary));
    QVERIFY2(address->summary.contains(QStringLiteral("R")), qPrintable(address->summary));
    QCOMPARE(result.stats.i2cDataBytes, 2);
    QCOMPARE(result.stats.i2cNacks, 1);

    bool sawNack = false;
    for (const BusEvent &event : result.events) {
        if (event.kind == QLatin1String(kinds::kI2cData)
            && event.summary.contains(QStringLiteral("NACK"))) {
            sawNack = true;
            QVERIFY(!event.error); // a NACK is a normal response, not a violation
        }
    }
    QVERIFY(sawNack);
}

void TestBus::i2cRepeatedStart()
{
    I2cWave wave;
    wave.start();
    wave.byte(quint8(0x10 << 1), true);
    wave.byte(0x01, true);
    wave.repeatedStart();
    wave.byte(quint8((0x10 << 1) | 1), true);
    wave.byte(0x02, true);
    wave.stop();
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    I2cConfig config;
    config.scl = QStringLiteral("SCL");
    config.sda = QStringLiteral("SDA");
    const DecodeResult result = decodeI2c(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kI2cRepeatStart), 1);
    QCOMPARE(countKind(result, kinds::kI2cAddress), 2);
    QCOMPARE(countKind(result, kinds::kI2cTransfer), 2);
    QCOMPARE(result.stats.i2cRepeatedStarts, 1);
    QCOMPARE(result.stats.i2cTransactions, 2);
    QCOMPARE(result.stats.i2cDataBytes, 2);
}

void TestBus::i2cPartialTransactionIsError()
{
    I2cWave wave;
    wave.start();
    wave.byte(quint8(0x3C << 1), true);
    wave.byte(0x01, true);
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    I2cConfig config;
    config.scl = QStringLiteral("SCL");
    config.sda = QStringLiteral("SDA");
    const DecodeResult result = decodeI2c(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    const BusEvent *transfer = firstKind(result, kinds::kI2cTransfer);
    QVERIFY(transfer != nullptr);
    QVERIFY(transfer->error);
    QVERIFY2(transfer->detail.contains(QStringLiteral("没有 STOP")),
             qPrintable(transfer->detail));
    QCOMPARE(result.stats.i2cTransactions, 1);
    QCOMPARE(result.stats.errors, 1);
}

void TestBus::spiMode0CsFramesWords()
{
    SpiWave wave(0);
    wave.begin();
    wave.word(0xA5, 0xFF, 8, true);
    wave.word(0x3C, 0x00, 8, true);
    wave.end();
    wave.begin();
    wave.word(0x11, 0x22, 8, true);
    wave.end();
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    const SpiConfig config = spiConfig(0, 8);
    const DecodeResult result = decodeSpi(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kSpiWord), 3);
    QCOMPARE(countKind(result, kinds::kSpiTransfer), 2);
    QCOMPARE(result.stats.spiWords, 3);
    QCOMPARE(result.stats.spiTransfers, 2);
    QCOMPARE(result.stats.errors, 0);

    const BusEvent *word = firstKind(result, kinds::kSpiWord);
    QVERIFY(word != nullptr);
    QVERIFY2(word->summary.contains(QStringLiteral("M:0xA5")), qPrintable(word->summary));
    QVERIFY2(word->summary.contains(QStringLiteral("S:0xFF")), qPrintable(word->summary));
    QVERIFY2(word->detail.contains(QStringLiteral("模式 0")), qPrintable(word->detail));
}

void TestBus::spiMode3BothLines()
{
    SpiWave wave(3);
    wave.begin();
    wave.word(0x96, 0x69, 8, true);
    wave.end();
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    const SpiConfig config = spiConfig(3, 8);
    const DecodeResult result = decodeSpi(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kSpiWord), 1);
    const BusEvent *word = firstKind(result, kinds::kSpiWord);
    QVERIFY(word != nullptr);
    QVERIFY2(word->summary.contains(QStringLiteral("M:0x96")), qPrintable(word->summary));
    QVERIFY2(word->summary.contains(QStringLiteral("S:0x69")), qPrintable(word->summary));
    QVERIFY2(word->detail.contains(QStringLiteral("模式 3")), qPrintable(word->detail));
}

void TestBus::spiWithoutCsGroupsByBitCount()
{
    SpiWave wave(0);
    wave.word(0x01, 0x00, 8, true);
    wave.word(0x02, 0x00, 8, true);
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    SpiConfig config = spiConfig(0, 8);
    config.cs.clear();
    const DecodeResult result = decodeSpi(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kSpiWord), 2);
    QCOMPARE(countKind(result, kinds::kSpiTransfer), 1);
    QCOMPARE(result.stats.spiWords, 2);

    bool sawFirst = false;
    bool sawSecond = false;
    for (const BusEvent &event : result.events) {
        if (event.kind == QLatin1String(kinds::kSpiWord)) {
            sawFirst = sawFirst || event.summary.contains(QStringLiteral("M:0x01"));
            sawSecond = sawSecond || event.summary.contains(QStringLiteral("M:0x02"));
        }
    }
    QVERIFY(sawFirst);
    QVERIFY(sawSecond);
}

void TestBus::spiCsMidWordAndLsbOrder()
{
    SpiWave mid(0);
    mid.begin();
    mid.bits(0xA, 4);
    mid.end();
    QVERIFY2(mid.error().isEmpty(), qPrintable(mid.error()));

    const SpiConfig config = spiConfig(0, 8);
    const DecodeResult partial = decodeSpi(mid.take(), config);
    QVERIFY2(partial.ok, qPrintable(partial.error));
    QCOMPARE(countKind(partial, kinds::kSpiWord), 0);
    QCOMPARE(resultErrors(partial), 1);
    QCOMPARE(partial.stats.spiErrors, 1);
    const BusEvent *error = firstKind(partial, kinds::kSpiError);
    QVERIFY(error != nullptr);
    QVERIFY(error->error);
    QVERIFY2(error->summary.contains(QStringLiteral("CS")), qPrintable(error->summary));

    SpiWave lsb(0);
    lsb.begin();
    lsb.word(0x01, 0x00, 8, false);
    lsb.end();
    QVERIFY2(lsb.error().isEmpty(), qPrintable(lsb.error()));

    SpiConfig lsbConfig = spiConfig(0, 8, SpiBitOrder::LsbFirst);
    const DecodeResult result = decodeSpi(lsb.take(), lsbConfig);
    QVERIFY2(result.ok, qPrintable(result.error));
    const BusEvent *word = firstKind(result, kinds::kSpiWord);
    QVERIFY(word != nullptr);
    QVERIFY2(word->summary.contains(QStringLiteral("M:0x01")), qPrintable(word->summary));

    // The capture ends while CS is still low: the partial word must say so
    // instead of pretending CS was released.
    SpiWave truncated(0);
    truncated.begin();
    truncated.bits(0xA, 4);
    QVERIFY2(truncated.error().isEmpty(), qPrintable(truncated.error()));
    const DecodeResult ended = decodeSpi(truncated.take(), config);
    QVERIFY2(ended.ok, qPrintable(ended.error));
    const BusEvent *endError = firstKind(ended, kinds::kSpiError);
    QVERIFY(endError != nullptr);
    QVERIFY2(endError->summary.contains(QStringLiteral("采集结束")),
             qPrintable(endError->summary));
}

void TestBus::spiTwelveBitWords()
{
    SpiWave wave(0);
    wave.begin();
    wave.word(0x0A5, 0x123, 12, true);
    wave.end();
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    const SpiConfig config = spiConfig(0, 12);
    const DecodeResult result = decodeSpi(wave.take(), config);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(countKind(result, kinds::kSpiWord), 1);
    const BusEvent *word = firstKind(result, kinds::kSpiWord);
    QVERIFY(word != nullptr);
    QVERIFY2(word->summary.contains(QStringLiteral("M:0x0A5")), qPrintable(word->summary));
    QVERIFY2(word->summary.contains(QStringLiteral("S:0x123")), qPrintable(word->summary));
    QVERIFY2(word->detail.contains(QStringLiteral("12 位")), qPrintable(word->detail));
}

void TestBus::decodeRejectsInvalidConfig()
{
    Capture empty(QStringList{QStringLiteral("CH0")});
    BusDecodeConfig config;
    config.protocol = BusProtocol::Uart;
    config.uart = uartConfig(QStringLiteral("RX"));
    DecodeResult missing = runDecode(empty, config);
    QVERIFY(!missing.ok);
    QVERIFY2(missing.error.contains(QStringLiteral("不在")), qPrintable(missing.error));

    config.uart = uartConfig(QStringLiteral("CH0"));
    DecodeResult validEmpty = runDecode(empty, config);
    QVERIFY2(validEmpty.ok, qPrintable(validEmpty.error));
    QCOMPARE(validEmpty.events.size(), 0);

    config.uart = uartConfig(QStringLiteral("CH0"), 1000, 4);
    QVERIFY(!validateDecodeConfig(config).isEmpty());
    config.uart = uartConfig(QStringLiteral("CH0"), 0);
    QVERIFY(!validateDecodeConfig(config).isEmpty());
    config.uart = uartConfig(QStringLiteral("CH0"), 1000, 8, UartParity::None, 3);
    QVERIFY(!validateDecodeConfig(config).isEmpty());

    BusDecodeConfig i2c;
    i2c.protocol = BusProtocol::I2c;
    i2c.i2c.scl = QStringLiteral("CH0");
    i2c.i2c.sda = QStringLiteral("ch0");
    QVERIFY(!validateDecodeConfig(i2c).isEmpty());

    BusDecodeConfig spi;
    spi.protocol = BusProtocol::Spi;
    spi.spi = spiConfig(0, 3);
    spi.spi.mosi = QStringLiteral("CH0");
    QVERIFY2(validateDecodeConfig(spi).contains(QStringLiteral("4..32")),
             qPrintable(validateDecodeConfig(spi)));

    spi.spi = spiConfig(0, 8);
    spi.spi.mosi.clear();
    spi.spi.miso.clear();
    QVERIFY(!validateDecodeConfig(spi).isEmpty());
}

void TestBus::serviceLoadsAndDecodes()
{
    const UartConfig uart = uartConfig();
    UartWave wave(uart.baud, uart);
    wave.frame(0x41);
    QVERIFY2(wave.error().isEmpty(), qPrintable(wave.error()));

    auto reader = std::make_shared<FakeReader>();
    reader->data = wave.csv().toUtf8();
    BusLimits limits;
    BusService service(reader, limits);
    CapturingListener listener;
    service.subscribe(&listener);

    QString error;
    QVERIFY2(service.loadFile(QStringLiteral("memory.csv"), &error), qPrintable(error));
    QVERIFY(waitForSnapshot(service, [](const BusSnapshotPtr &snapshot) {
        return snapshot && snapshot->state == BusState::Ready && snapshot->rows > 0;
    }));
    BusSnapshotPtr loaded = service.snapshot();
    QCOMPARE(loaded->channelNames, QStringList({QStringLiteral("CH0")}));
    QVERIFY(listener.count() >= 1);

    QVERIFY2(service.decode(uartRequest(uart), &error), qPrintable(error));
    QVERIFY(waitForSnapshot(service, [](const BusSnapshotPtr &snapshot) {
        return snapshot && snapshot->state == BusState::Ready && snapshot->totalEvents > 0;
    }));
    BusSnapshotPtr decoded = service.snapshot();
    QCOMPARE(decoded->stats.uartBytes, 1);
    QCOMPARE(decoded->events.size(), 1);
    QCOMPARE(decoded->events.first().kind, QStringLiteral("uart.byte"));

    service.shutdown();
}

void TestBus::serviceReportsMissingFileAndDecodeBeforeLoad()
{
    auto reader = std::make_shared<FakeReader>();
    reader->fail = true;
    reader->errorMessage = QStringLiteral("读不到这个文件");
    BusService service(reader);

    BusDecodeConfig config;
    config.protocol = BusProtocol::Uart;
    config.uart = uartConfig();
    QString error;
    QVERIFY(!service.decode(config, &error));
    QVERIFY2(error.contains(QStringLiteral("尚未加载")), qPrintable(error));

    QVERIFY2(service.loadFile(QStringLiteral("missing.csv"), &error), qPrintable(error));
    QVERIFY(waitForSnapshot(service, [](const BusSnapshotPtr &snapshot) {
        return snapshot && snapshot->state == BusState::Error;
    }));
    QVERIFY2(service.snapshot()->error.contains(QStringLiteral("读不到这个文件")),
             qPrintable(service.snapshot()->error));

    error.clear();
    QVERIFY2(service.loadFile(QStringLiteral("missing.csv"), &error), qPrintable(error));
    service.shutdown();
}

void TestBus::bridgeBoundedQueue()
{
    BusBridge bridge(nullptr, 2, 1000);
    QVector<BusSnapshotPtr> delivered;
    QVector<int> droppedSignals;
    connect(&bridge, &BusBridge::snapshotReady, &bridge,
            [&delivered](const BusSnapshotPtr &snapshot) { delivered.append(snapshot); });
    connect(&bridge, &BusBridge::snapshotsDropped, &bridge,
            [&droppedSignals](int count) { droppedSignals.append(count); });

    for (quint64 revision = 1; revision <= 3; ++revision) {
        auto snapshot = std::make_shared<BusSnapshot>();
        snapshot->revision = revision;
        bridge.onSnapshot(snapshot);
    }
    QCOMPARE(bridge.droppedCount(), 1);
    QMetaObject::invokeMethod(&bridge, "drain", Qt::DirectConnection);
    QCOMPARE(delivered.size(), 2);
    QCOMPARE(delivered.at(0)->revision, quint64(2)); // the oldest was dropped
    QCOMPARE(delivered.at(1)->revision, quint64(3));
    QCOMPARE(droppedSignals, QVector<int>({1}));
    QCOMPARE(bridge.droppedCount(), 0);
    QCOMPARE(bridge.pending(), 0);
}

void TestBus::paneRendersSnapshot()
{
    FakeApi api;
    BusPane pane(api);
    QVERIFY(!pane.decodeButton()->isEnabled());

    QVector<BusEvent> events;
    events.append(makeEvent(0.001, BusProtocol::Uart, QStringLiteral("uart.byte"),
                            QStringLiteral("0x41 'A'")));
    events.append(makeEvent(0.002, BusProtocol::Uart, QStringLiteral("uart.error"),
                            QStringLiteral("停止位错误"), true, QStringLiteral("详情")));
    api.setSnapshot(makeSnapshot(BusProtocol::Uart, events,
                                 {QStringLiteral("CH0"), QStringLiteral("CH1")}));
    pane.applySnapshot(api.snapshot());

    QCOMPARE(pane.eventsTable()->rowCount(), 2);
    QCOMPARE(pane.eventsTable()->item(0, 3)->text(), QStringLiteral("0x41 'A'"));
    QCOMPARE(pane.eventsTable()->item(1, 5)->text(), QStringLiteral("是"));
    QVERIFY(pane.summaryLabel()->text().contains(QStringLiteral("通道 2")));
    QVERIFY(pane.statsLabel()->text().contains(QStringLiteral("事件 2")));
    QVERIFY(pane.errorLabel()->isHidden());
    QVERIFY(pane.decodeButton()->isEnabled());
    QVERIFY(pane.exportButton()->isEnabled());

    BusSnapshot errored = *api.snapshot();
    errored.revision = 2;
    errored.state = BusState::Error;
    errored.error = QStringLiteral("解析失败");
    api.setSnapshot(errored);
    pane.applySnapshot(api.snapshot());
    QVERIFY(!pane.errorLabel()->isHidden());
    QVERIFY(pane.errorText().contains(QStringLiteral("解析失败")));
}

void TestBus::paneLoadsAndDecodesWithSettings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString settingsPath = dir.filePath(QStringLiteral("settings.ini"));
    const QString csvPath = dir.filePath(QStringLiteral("capture.csv"));
    Settings settings(settingsPath);

    FakeApi api;
    api.setSnapshot(makeSnapshot(BusProtocol::Uart, {},
                                 {QStringLiteral("CH0"), QStringLiteral("CH1")}));
    bool pickerCalled = false;
    BusPane::ExportPicker exportPicker;
    BusPane pane(api, &settings,
                 [&](QWidget *) {
                     pickerCalled = true;
                     return csvPath;
                 },
                 exportPicker, nullptr);
    pane.applySnapshot(api.snapshot());

    pane.openButton()->click();
    QVERIFY(pickerCalled);
    QCOMPARE(api.loads, QStringList({csvPath}));
    QCOMPARE(settings.stringValue(QStringLiteral("bus/lastPath")), csvPath);

    pane.protocolCombo()->setCurrentIndex(
        pane.protocolCombo()->findData(int(BusProtocol::Uart)));
    const int channelIndex = pane.uartChannelCombo()->findData(QStringLiteral("CH0"));
    QVERIFY(channelIndex >= 0);
    pane.uartChannelCombo()->setCurrentIndex(channelIndex);
    pane.baudSpin()->setValue(9600);
    pane.dataBitsCombo()->setCurrentIndex(pane.dataBitsCombo()->findData(7));
    pane.parityCombo()->setCurrentIndex(pane.parityCombo()->findData(int(UartParity::Even)));
    pane.stopBitsCombo()->setCurrentIndex(pane.stopBitsCombo()->findData(2));
    pane.decodeButton()->click();

    QCOMPARE(api.decodes.size(), 1);
    const BusDecodeConfig config = api.decodes.first();
    QCOMPARE(config.protocol, BusProtocol::Uart);
    QCOMPARE(config.uart.channel, QStringLiteral("CH0"));
    QCOMPARE(config.uart.baud, 9600);
    QCOMPARE(config.uart.dataBits, 7);
    QCOMPARE(config.uart.parity, UartParity::Even);
    QCOMPARE(config.uart.stopBits, 2);

    QCOMPARE(settings.stringValue(QStringLiteral("bus/uartChannel")), QStringLiteral("CH0"));
    QCOMPARE(settings.intValue(QStringLiteral("bus/uartBaud")), 9600);
    QCOMPARE(settings.intValue(QStringLiteral("bus/uartDataBits")), 7);
    QCOMPARE(settings.intValue(QStringLiteral("bus/uartParity")), int(UartParity::Even));
    QCOMPARE(settings.intValue(QStringLiteral("bus/uartStopBits")), 2);

    // A second pane reads the same config and preselects the channel by name.
    BusPane reopened(api, &settings);
    reopened.applySnapshot(api.snapshot());
    QCOMPARE(reopened.uartChannelCombo()->currentData().toString(), QStringLiteral("CH0"));
    QCOMPARE(reopened.baudSpin()->value(), 9600);
}

void TestBus::paneRejectsInvalidConfig()
{
    FakeApi api;
    api.setSnapshot(makeSnapshot(BusProtocol::I2c, {},
                                 {QStringLiteral("CH0")}));
    BusPane pane(api);
    pane.applySnapshot(api.snapshot());
    pane.protocolCombo()->setCurrentIndex(
        pane.protocolCombo()->findData(int(BusProtocol::I2c)));
    pane.i2cSclCombo()->setCurrentIndex(pane.i2cSclCombo()->findData(QStringLiteral("CH0")));
    pane.i2cSdaCombo()->setCurrentIndex(pane.i2cSdaCombo()->findData(QStringLiteral("CH0")));
    pane.decodeButton()->click();
    QCOMPARE(api.decodes.size(), 0);
    QVERIFY(!pane.errorLabel()->isHidden());
    QVERIFY2(pane.errorText().contains(QStringLiteral("同一通道")),
             qPrintable(pane.errorText()));
}

void TestBus::paneExportsCsv()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("events.csv"));

    FakeApi api;
    BusPane pane(api);
    QVector<BusEvent> events;
    events.append(makeEvent(0.000001, BusProtocol::I2c, QStringLiteral("i2c.address"),
                            QStringLiteral("0x3C W, ACK"), false,
                            QStringLiteral("地址 \"3C\"")));
    api.setSnapshot(makeSnapshot(BusProtocol::I2c, events));
    pane.applySnapshot(api.snapshot());

    QString error;
    QVERIFY2(pane.exportCsv(path, &error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray data = file.readAll();
    QVERIFY(data.startsWith("\xEF\xBB\xBF"));
    QVERIFY(data.contains("time_s,protocol,kind,summary,detail,error"));
    QVERIFY(data.contains("i2c.address"));
    QVERIFY(data.contains("\"0x3C W, ACK\"")); // comma forces quoting
    QVERIFY(data.contains("\"地址 \"\"3C\"\"\"")); // quotes are doubled
}

void TestBus::moduleIdentityAndActivation()
{
    auto module = egt::createBusModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("bus"));
    QCOMPARE(module->title(), QStringLiteral("总线分析"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FakeHost host;
    host.workspacePath = dir.path();
    host.registry.add<Settings>(
        std::make_shared<Settings>(dir.filePath(QStringLiteral("settings.ini"))));

    module->activate(host);
    QCOMPARE(int(host.panes.size()), 1);
    QCOMPARE(host.panes.first().id, QStringLiteral("bus.main"));
    QCOMPARE(host.panes.first().title, QStringLiteral("总线分析"));
    QWidget *widget = host.panes.first().spec.create(nullptr);
    QVERIFY(widget != nullptr);
    QVERIFY(qobject_cast<BusPane *>(widget) != nullptr);

    module->deactivate();
    module->deactivate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(host.errors.isEmpty());

    // Activation opens nothing: no CSV is loaded and decoding stays disabled.
    module->activate(host);
    QCOMPARE(int(host.panes.size()), 2);
    QWidget *second = host.panes.last().spec.create(nullptr);
    auto *pane = qobject_cast<BusPane *>(second);
    QVERIFY(pane != nullptr);
    QVERIFY(!pane->decodeButton()->isEnabled());
    QCOMPARE(pane->sourceLabel()->text(), QStringLiteral("未加载 CSV"));
    module->deactivate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(host.errors.isEmpty());
}

QTEST_MAIN(TestBus)
#include "tst_bus.moc"
