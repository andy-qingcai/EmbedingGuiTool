#include "core/RawSource.h"
#include "tools/serial/application/SerialService.h"
#include "tools/serial/domain/Framing.h"
#include "tools/serial/domain/SerialConfig.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace egt::serial;

namespace {
template <typename Predicate>
bool waitFor(Predicate predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    return true;
}

class RawCollector final : public egt::IRawSourceListener {
public:
    void onRawChunk(const egt::RawChunk &chunk) override
    {
        chunks.append(chunk);
        totalBytes += chunk.bytes.size();
    }
    void onSourceSessions(const QList<egt::SourceSessionInfo> &sessions) override
    {
        lastSessions = sessions;
    }

    QList<egt::RawChunk> chunks;
    QList<egt::SourceSessionInfo> lastSessions;
    int totalBytes = 0;
};
} // namespace

class TestSerial : public QObject {
    Q_OBJECT
private slots:
    void configValidation();
    void chunkFramerMakesDataRecords();
    void lineFramerHandlesChunkBoundaries();
    void lineFramerForceSplitsLongLines();
    void serviceOpensVirtualSensorAndRecords();
    void serviceEchoesWrites();
    void rawSourcePublishesChunksAndSessions();
    void serviceRejectsBusyEndpoint();
    void captureFilesAreWritten();
    void captureCanBeToggledWhileOpen();
    void lineFramingReachesListeners();
};

void TestSerial::configValidation()
{
    SerialConfig config;
    QString error;
    QVERIFY(!validateSerialConfig(config, &error));
    config.endpoint = QStringLiteral("sim://perf");
    QVERIFY(validateSerialConfig(config, &error));
    config.baudRate = 0;
    QVERIFY(!validateSerialConfig(config, &error));
    config.baudRate = 115200;
    config.parity = Parity::Even;
    QCOMPARE(paritySymbol(config.parity), QStringLiteral("E"));
    QVERIFY(config.isVirtual());
    QCOMPARE(config.scheme(), QStringLiteral("sim"));
}

void TestSerial::chunkFramerMakesDataRecords()
{
    ChunkFramer framer;
    const auto records = framer.feed(QByteArrayLiteral("abc"), 42);
    QCOMPARE(records.size(), 1);
    QCOMPARE(records[0].kind, RecordKind::Data);
    QCOMPARE(records[0].data, QByteArrayLiteral("abc"));
    QCOMPARE(records[0].timestampNs, qint64(42));
}

void TestSerial::lineFramerHandlesChunkBoundaries()
{
    LineFramer framer;
    auto records = framer.feed(QByteArrayLiteral("ab\r"), 1);
    QCOMPARE(records.size(), 0); // a trailing CR may still become CRLF
    records = framer.feed(QByteArrayLiteral("\ncd\n"), 2);
    QCOMPARE(records.size(), 2);
    QCOMPARE(records[0].data, QByteArrayLiteral("ab\r\n"));
    QCOMPARE(records[0].timestampNs, qint64(1));
    QCOMPARE(records[1].data, QByteArrayLiteral("cd\n"));
    QCOMPARE(records[1].timestampNs, qint64(2));
    records = framer.flush();
    QCOMPARE(records.size(), 0);
}

void TestSerial::lineFramerForceSplitsLongLines()
{
    LineFramer framer({QByteArrayLiteral("\n")}, 4);
    const auto records = framer.feed(QByteArrayLiteral("123456789"), 7);
    QCOMPARE(records.size(), 2);
    QCOMPARE(records[0].data, QByteArrayLiteral("1234"));
    QVERIFY(records[0].truncated);
    QCOMPARE(records[1].data, QByteArrayLiteral("5678"));
    QVERIFY(records[1].truncated);
    QCOMPARE(framer.pendingBytes(), 1);
}

void TestSerial::serviceOpensVirtualSensorAndRecords()
{
    QTemporaryDir dir;
    SerialService service(dir.path());
    SerialConfig config;
    config.endpoint = QStringLiteral("sim://sensor");
    QString error;
    const QString id = service.openSession(config, false, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    QVERIFY(waitFor([&service, &id]() {
        const auto snapshot = service.session(id);
        return snapshot.has_value() && snapshot->state == SessionState::Open
            && snapshot->rxBytes > 0;
    }));
    QVERIFY(waitFor([&service, &id]() {
        const auto snapshot = service.session(id);
        return snapshot.has_value() && snapshot->rxBytes >= 20;
    }));
    service.closeSession(id);
    QVERIFY(waitFor([&service, &id]() { return !service.session(id).has_value(); }));
    service.shutdown();
}

void TestSerial::serviceEchoesWrites()
{
    QTemporaryDir dir;
    SerialService service(dir.path());
    SerialConfig config;
    config.endpoint = QStringLiteral("sim://echo");
    QString error;
    const QString id = service.openSession(config, false, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    QVERIFY(waitFor([&service, &id]() {
        const auto snapshot = service.session(id);
        return snapshot.has_value() && snapshot->state == SessionState::Open;
    }));
    QStringList seen;
    struct Collector : SerialListener {
        QStringList *seen = nullptr;
        void onRecords(const QString &, const QList<StreamRecord> &records) override
        {
            for (const StreamRecord &record : records) {
                seen->append(record.text);
            }
        }
        void onSessionChanged(const SessionSnapshot &) override {}
    } collector;
    collector.seen = &seen;
    service.subscribe(&collector);
    QCOMPARE(service.send(id, QByteArrayLiteral("ping"), &error), qint64(4));
    QVERIFY(waitFor([&seen]() { return seen.contains(QStringLiteral("ping")); }));
    service.unsubscribe(&collector);
    service.closeSession(id);
    QVERIFY(waitFor([&service, &id]() { return !service.session(id).has_value(); }));
    service.shutdown();
}

void TestSerial::rawSourcePublishesChunksAndSessions()
{
    QTemporaryDir dir;
    SerialService service(dir.path());
    RawCollector collector;
    service.subscribe(static_cast<egt::IRawSourceListener *>(&collector));
    QString error;
    const QString id = service.openSession(egt::SourceOpenRequest{{}, 115200, false}, &error);
    Q_UNUSED(id);
    // The empty endpoint must be rejected synchronously without opening anything.
    QVERIFY(!error.isEmpty());

    const QString realId = service.openSession(
        egt::SourceOpenRequest{QStringLiteral("sim://binary"), 115200, false}, &error);
    QVERIFY2(!realId.isEmpty(), qPrintable(error));
    QVERIFY(waitFor([&collector]() { return collector.totalBytes >= 64; }));
    QVERIFY(!collector.chunks.isEmpty());
    QCOMPARE(collector.chunks.first().sessionId, realId);
    QVERIFY(waitFor([&collector]() {
        return !collector.lastSessions.isEmpty()
            && collector.lastSessions.first().state == egt::SourceState::Open;
    }));
    service.unsubscribe(static_cast<egt::IRawSourceListener *>(&collector));
    service.closeSession(realId);
    service.shutdown();
}

void TestSerial::serviceRejectsBusyEndpoint()
{
    QTemporaryDir dir;
    SerialService service(dir.path());
    SerialConfig config;
    config.endpoint = QStringLiteral("sim://perf");
    QString error;
    const QString first = service.openSession(config, false, &error);
    QVERIFY2(!first.isEmpty(), qPrintable(error));
    const QString second = service.openSession(config, false, &error);
    QVERIFY(second.isEmpty());
    QVERIFY(error.contains(QStringLiteral("占用")));
    service.shutdown();
}

void TestSerial::captureFilesAreWritten()
{
    QTemporaryDir dir;
    SerialService service(dir.path());
    SerialConfig config;
    config.endpoint = QStringLiteral("sim://binary");
    QString error;
    const QString id = service.openSession(config, true, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    QVERIFY(waitFor([&service, &id]() {
        const auto snapshot = service.session(id);
        return snapshot.has_value() && snapshot->rxBytes > 0
            && !snapshot->capturePath.isEmpty();
    }));
    const auto snapshot = service.session(id);
    QVERIFY(snapshot.has_value());
    const QString capturePath = snapshot->capturePath;
    service.closeSession(id);
    QVERIFY(waitFor([&service, &id]() { return !service.session(id).has_value(); }));
    QDir capture(capturePath);
    QVERIFY(capture.exists());
    const QStringList files = capture.entryList({QStringLiteral("*.bin"), QStringLiteral("*.log")});
    QVERIFY(!files.isEmpty());
    for (const QString &name : files) {
        QVERIFY(QFileInfo(capture.filePath(name)).size() > 0);
    }
    const QString binName = files.filter(QStringLiteral(".bin")).value(0);
    QFile bin(capture.filePath(binName));
    QVERIFY(bin.open(QIODevice::ReadOnly));
    const QByteArray blob = bin.readAll();
    QVERIFY(blob.startsWith("EGTS"));
    QCOMPARE(static_cast<quint8>(blob[4]), quint8(1));
    int offset = 8;
    int records = 0;
    while (offset + 13 <= blob.size()) {
        const quint8 direction = static_cast<quint8>(blob[offset]);
        QVERIFY(direction == 0 || direction == 1);
        quint32 length = 0;
        for (int i = 0; i < 4; ++i) {
            length = (length << 8) | static_cast<quint8>(blob[offset + 9 + i]);
        }
        QVERIFY(offset + 13 + static_cast<int>(length) <= blob.size());
        offset += 13 + static_cast<int>(length);
        ++records;
    }
    QCOMPARE(offset, blob.size());
    QVERIFY(records > 0);
    const QString logName = files.filter(QStringLiteral(".log")).value(0);
    QFile log(capture.filePath(logName));
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QString firstLine = QString::fromUtf8(log.readLine());
    QVERIFY(firstLine.startsWith(QStringLiteral("[20")));
    QVERIFY(firstLine.contains(QStringLiteral("] RX ")));
}

void TestSerial::lineFramingReachesListeners()
{
    QTemporaryDir dir;
    SerialService service(dir.path());
    SerialConfig config;
    config.endpoint = QStringLiteral("sim://sensor");
    QString error;
    const QString id = service.openSession(config, false, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    service.setFraming(id, FramingMode::Line);
    QList<StreamRecord> records;
    struct Collector : SerialListener {
        QList<StreamRecord> *records = nullptr;
        void onRecords(const QString &, const QList<StreamRecord> &batch) override
        {
            records->append(batch);
        }
        void onSessionChanged(const SessionSnapshot &) override {}
    } collector;
    collector.records = &records;
    service.subscribe(&collector);
    QVERIFY(waitFor([&records]() { return !records.isEmpty(); }));
    QVERIFY(records.first().kind == RecordKind::Line);
    QVERIFY(records.first().data.endsWith('\n'));
    service.unsubscribe(&collector);
    service.closeSession(id);
    QVERIFY(waitFor([&service, &id]() { return !service.session(id).has_value(); }));
    service.shutdown();
}

void TestSerial::captureCanBeToggledWhileOpen()
{
    QTemporaryDir dir;
    SerialService service(dir.path());
    SerialConfig config;
    config.endpoint = QStringLiteral("sim://binary");
    QString error;
    const QString id = service.openSession(config, false, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    QVERIFY(waitFor([&service, &id]() {
        const auto snapshot = service.session(id);
        return snapshot.has_value() && snapshot->state == SessionState::Open;
    }));
    QVERIFY(waitFor([&service, &id]() { return service.session(id)->rxBytes > 0; }));
    service.setCapture(id, true);
    QVERIFY(waitFor([&service, &id]() {
        const auto snapshot = service.session(id);
        return snapshot.has_value() && snapshot->capturing
            && !snapshot->capturePath.isEmpty();
    }));
    service.setCapture(id, false);
    QVERIFY(waitFor([&service, &id]() {
        const auto snapshot = service.session(id);
        return snapshot.has_value() && !snapshot->capturing;
    }));
    service.closeSession(id);
    QVERIFY(waitFor([&service, &id]() { return !service.session(id).has_value(); }));
    service.shutdown();
}

QTEST_MAIN(TestSerial)
#include "tst_serial.moc"
