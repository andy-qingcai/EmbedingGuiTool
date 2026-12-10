#include "tools/heatmap/domain/FrameSpec.h"
#include "tools/heatmap/domain/MatrixFrameDecoder.h"
#include "tools/heatmap/application/HeatmapSourceWorker.h"
#include "tools/serial/application/SerialService.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <cstring>

using namespace egt::heatmap;

namespace {
QByteArray u16le(quint16 value)
{
    QByteArray bytes(2, '\0');
    bytes[0] = static_cast<char>(value & 0xFF);
    bytes[1] = static_cast<char>((value >> 8) & 0xFF);
    return bytes;
}

QByteArray oneFrame(quint8 a, quint8 b, quint8 c, quint8 d)
{
    QByteArray frame;
    frame.append(char(0xAA));
    frame.append(char(0x55));
    frame.append(char(0x00)); // sequence byte, skipped by cellOffset
    frame.append(char(a));
    frame.append(char(b));
    frame.append(char(c));
    frame.append(char(d));
    frame.append(char(0x00)); // trailing checksum, skipped by frameLength
    return frame;
}
} // namespace

class TestHeatmap : public QObject {
    Q_OBJECT
private slots:
    void specValidation();
    void decodesFramesAndSkipsJunk();
    void resynchronisesAfterCorruption();
    void decodesU16Endianness();
    void decodesFloat32();
    void liveMatrixSourceProducesFrames();
};

void TestHeatmap::specValidation()
{
    FrameSpec spec;
    QString error;
    QVERIFY(spec.validate(&error));
    spec.rows = 0;
    QVERIFY(!spec.validate(&error));
    spec.rows = 2;
    spec.header.clear();
    spec.frameLength = 0;
    QVERIFY(!spec.validate(&error));
}

void TestHeatmap::decodesFramesAndSkipsJunk()
{
    FrameSpec spec;
    spec.header = QByteArray::fromHex("AA55");
    spec.rows = 2;
    spec.cols = 2;
    spec.format = CellFormat::U8;
    spec.cellOffset = 1;
    spec.frameLength = 8;
    MatrixFrameDecoder decoder(spec);
    QByteArray bytes = QByteArrayLiteral("junk");
    bytes.append(oneFrame(1, 2, 3, 4));
    bytes.append(oneFrame(5, 6, 7, 8));
    const auto frames = decoder.feed(bytes, 99);
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames[0].rows, 2);
    QCOMPARE(frames[0].cols, 2);
    QCOMPARE(frames[0].cells[0], 1.0);
    QCOMPARE(frames[0].cells[3], 4.0);
    QCOMPARE(frames[1].cells[3], 8.0);
    QCOMPARE(frames[0].timestampNs, qint64(99));
    QCOMPARE(decoder.skippedBytes(), quint64(4));
    QCOMPARE(decoder.badFrames(), quint64(0));
}

void TestHeatmap::resynchronisesAfterCorruption()
{
    FrameSpec spec;
    spec.header = QByteArray::fromHex("AA55");
    spec.rows = 1;
    spec.cols = 2;
    spec.cellOffset = 1;
    spec.frameLength = 6;
    MatrixFrameDecoder decoder(spec);
    QByteArray bytes = oneFrame(1, 2, 0, 0).left(5); // truncated, then a good frame
    bytes.append(oneFrame(9, 10, 0, 0));
    const auto frames = decoder.feed(bytes, 1);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames[0].cells[0], 1.0); // the byte stream still contains the first payload
}

void TestHeatmap::decodesU16Endianness()
{
    FrameSpec spec;
    spec.header.clear();
    spec.rows = 1;
    spec.cols = 2;
    spec.format = CellFormat::U16;
    spec.littleEndian = true;
    spec.cellOffset = 0;
    spec.frameLength = 4;
    MatrixFrameDecoder decoder(spec);
    QByteArray bytes = u16le(0x1234) + u16le(0xABCD);
    auto frames = decoder.feed(bytes, 0);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames[0].cells[0], double(0x1234));
    QCOMPARE(frames[0].cells[1], double(0xABCD));

    spec.littleEndian = false;
    decoder.setSpec(spec);
    frames = decoder.feed(bytes, 0);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames[0].cells[0], double(0x3412));
    QCOMPARE(frames[0].cells[1], double(0xCDAB));
}

void TestHeatmap::decodesFloat32()
{
    FrameSpec spec;
    spec.header.clear();
    spec.rows = 1;
    spec.cols = 1;
    spec.format = CellFormat::F32;
    spec.littleEndian = true;
    spec.cellOffset = 0;
    spec.frameLength = 4;
    const float value = 1.5F;
    QByteArray bytes(reinterpret_cast<const char *>(&value), sizeof(value));
    MatrixFrameDecoder decoder(spec);
    const auto frames = decoder.feed(bytes, 0);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames[0].cells[0], 1.5);
}

void TestHeatmap::liveMatrixSourceProducesFrames()
{
    QTemporaryDir dir;
    egt::serial::SerialService service(dir.path());
    egt::serial::SerialConfig config;
    config.endpoint = QStringLiteral("sim://matrix");
    QString error;
    const QString id = service.openSession(config, false, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    HeatmapSourceWorker worker(&service, id);
    QSignalSpy spy(&worker, &HeatmapSourceWorker::frameReady);
    QThread thread;
    worker.moveToThread(&thread);
    thread.start();
    worker.attach();
    QMetaObject::invokeMethod(&worker, "start", Qt::QueuedConnection);
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() > 0, 3000);
    QMetaObject::invokeMethod(&worker, "stop", Qt::BlockingQueuedConnection);
    worker.detach();
    thread.quit();
    QVERIFY(thread.wait(3000));
    service.closeSession(id);
    service.shutdown();
}

QTEST_GUILESS_MAIN(TestHeatmap)
#include "tst_heatmap.moc"
