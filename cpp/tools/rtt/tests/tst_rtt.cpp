#include "application/RttDtos.h"
#include "application/RttFacade.h"
#include "application/RttService.h"
#include "domain/GdbRsp.h"
#include "domain/Layout.h"
#include "domain/Ring.h"
#include "domain/RttError.h"
#include "infrastructure/GdbSession.h"
#include "module.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "presentation/RttBridge.h"
#include "presentation/RttPane.h"
#include "tests/FakeTarget.h"

#include <QtTest>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTcpServer>
#include <QWidget>

#include <functional>
#include <memory>
#include <mutex>

using namespace egt;
using namespace egt::rtt;
using namespace egt::rtt::test;

namespace {

QByteArray framePacket(const QByteArray &payload)
{
    quint32 sum = 0;
    for (char byte : payload) {
        sum += static_cast<unsigned char>(byte);
    }
    return QByteArray("$") + payload + QByteArray("#")
        + QByteArray::number(sum & 0xFF, 16).rightJustified(2, '0');
}

QByteArray appendU32To(QByteArray &out, quint32 value)
{
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
    out.append(static_cast<char>((value >> 16) & 0xFF));
    out.append(static_cast<char>((value >> 24) & 0xFF));
    return out;
}

template <typename Fn>
bool throwsKind(Fn fn, RttErrorKind kind)
{
    try {
        fn();
    } catch (const RttError &error) {
        return error.kind() == kind;
    } catch (...) {
        return false;
    }
    return false;
}

/// An RSP transport that hands out prepared chunks and records what was sent.
class ScriptedTransport : public RttTransport {
public:
    QVector<QByteArray> chunks;
    QVector<QByteArray> written;
    bool closed = false;

    void write(const QByteArray &data) override { written.append(data); }

    QByteArray read(int size, int timeoutMs) override
    {
        Q_UNUSED(size);
        Q_UNUSED(timeoutMs);
        if (chunks.isEmpty()) {
            return {};
        }
        return chunks.takeFirst();
    }

    void close() override { closed = true; }
};

/// A bounded reader: bytes at or beyond ``limit`` read short.
class ShortReader : public MemoryReader {
public:
    ShortReader(const MemoryImage &image, quint64 limit) : m_image(image), m_limit(limit) {}

    QByteArray readMemory(quint64 address, int length) const override
    {
        if (address >= m_limit) {
            return {};
        }
        const quint64 available = m_limit - address;
        return m_image.readMemory(address, static_cast<int>(std::min<quint64>(length, available)));
    }

private:
    const MemoryImage &m_image;
    quint64 m_limit;
};

class RecordingListener : public RttListener {
public:
    void onData(const RttDataEvent &event) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_data.append(event);
    }

    void onSnapshot(const RttSnapshot &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshots.append(snapshot);
    }

    void onStats(const RttSnapshot &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stats.append(snapshot);
    }

    void onLog(const RttLogEvent &event) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_logs.append(event);
    }

    QByteArray text() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        QByteArray all;
        for (const RttDataEvent &event : m_data) {
            all.append(event.data);
        }
        return all;
    }

    QStringList logMessages() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        QStringList messages;
        for (const RttLogEvent &event : m_logs) {
            messages.append(event.message);
        }
        return messages;
    }

private:
    mutable std::mutex m_mutex;
    QVector<RttDataEvent> m_data;
    QVector<RttSnapshot> m_snapshots;
    QVector<RttSnapshot> m_stats;
    QVector<RttLogEvent> m_logs;
};

bool waitSnapshot(const RttApi &api, const std::function<bool(const RttSnapshot &)> &predicate,
                  int timeoutMs = 3000)
{
    return waitUntil([&api, &predicate]() { return predicate(api.snapshot()); }, timeoutMs);
}

} // namespace

// ---------------------------------------------------------------------------
// Domain: RSP codec, control block, ring buffers
// ---------------------------------------------------------------------------

class TestDomain : public QObject {
    Q_OBJECT
private slots:
    void rspChecksumAndFrame();
    void rspEscapingAndRle();
    void rspRejectsBadFrames();
    void rspReplyParsers();
    void rspMemoryCommands();
    void rspClientSkipsConsoleAndAcks();
    void rspClientRetriesAfterNak();
    void rspClientNaksBadServerChecksum();
    void controlBlockSimpleLayout();
    void controlBlockSegger64BitAndDetection();
    void controlBlockValidationFails();
    void ringArithmeticAndWrap();
    void ringDownWriteTruncates();
    void ringDirectionAndShortRead();
};

void TestDomain::rspChecksumAndFrame()
{
    QCOMPARE(checksum("abc"), quint8(0x26));
    QCOMPARE(checksum(""), quint8(0));
    const QByteArray packet = encodePacket("m0,1");
    QCOMPARE(packet, QByteArray("$m0,1#fa"));
    const DecodedPacket decoded = decodePacket(packet);
    QCOMPARE(decoded.payload, QByteArray("m0,1"));
    QCOMPARE(decoded.consumed, packet.size());
}

void TestDomain::rspEscapingAndRle()
{
    const QByteArray payload("}#$*", 4);
    const QByteArray packet = encodePacket(payload);
    QVERIFY(packet.startsWith(QByteArray("$}\x5d}\x03}\x04}\x0a#")));
    const DecodedPacket decoded = decodePacket(packet);
    QCOMPARE(decoded.payload, payload);
    QCOMPARE(decoded.consumed, packet.size());

    // A literal '*' must travel escaped as '}' + ('*' ^ 0x20).
    QCOMPARE(decodePayload(QByteArray("}\x0a", 2)), QByteArray("*"));
    QCOMPARE(encodePacket("*"), QByteArray("$}\x0a#87"));
}

void TestDomain::rspRejectsBadFrames()
{
    // 0x61 + 0x62 + 0x63 = 0x126 -> checksum 0x26, not 0x00.
    QVERIFY(throwsKind([] { decodePacket(QByteArray("$abc#00")); }, RttErrorKind::RspChecksum));
    QVERIFY(throwsKind([] { decodePacket(QByteArray("abc")); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { decodePacket(QByteArray("$abc")); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { decodePacket(QByteArray("$abc#zz")); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { decodePayload(QByteArray("}")); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { decodePayload(QByteArray("*!")); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { decodePayload(QByteArray("A*")); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { decodePayload(QByteArray("A*\x01", 3)); }, RttErrorKind::RspProtocol));

    const QByteArray good = encodePacket("abc");
    const QByteArray trailing = good + QByteArray("tail");
    QCOMPARE(decodePacket(trailing).consumed, good.size());
}

void TestDomain::rspReplyParsers()
{
    QCOMPARE(parseMemoryReply(QByteArray("0102ff")), QByteArray("\x01\x02\xff", 3));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray("E14")); }, RttErrorKind::RspRemote));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray()); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray("0")); }, RttErrorKind::RspProtocol));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray("zz")); }, RttErrorKind::RspProtocol));

    parseWriteReply(QByteArray("OK"));
    QVERIFY(throwsKind([] { parseWriteReply(QByteArray("E01")); }, RttErrorKind::RspRemote));
    QVERIFY(throwsKind([] { parseWriteReply(QByteArray("XX")); }, RttErrorKind::RspProtocol));

    const QMap<QString, QString> features =
        parseSupportedReply(QByteArray("PacketSize=4000;qXfer:features:read-"));
    QCOMPARE(features.size(), 2);
    QCOMPARE(features.value(QStringLiteral("PacketSize")), QStringLiteral("4000"));
    QCOMPARE(features.value(QStringLiteral("qXfer:features:read-")), QString());
    QVERIFY(parseSupportedReply(QByteArray("E01")).isEmpty());

    QCOMPARE(parseStopReply(QByteArray("T05thread:1;")), QStringLiteral("T05thread:1;"));
    QVERIFY(throwsKind([] { parseStopReply(QByteArray("E01")); }, RttErrorKind::RspRemote));
    QVERIFY(throwsKind([] { parseStopReply(QByteArray()); }, RttErrorKind::RspProtocol));
}

void TestDomain::rspMemoryCommands()
{
    QCOMPARE(readMemoryCommand(0x20000000, 16), QByteArray("m20000000,10"));
    QCOMPARE(writeMemoryCommand(0x20000000, QByteArray("\x01\x02", 2)),
             QByteArray("M20000000,2:0102"));
    QCOMPARE(readMemoryCommand(0, 0), QByteArray("m0,0"));
}

void TestDomain::rspClientSkipsConsoleAndAcks()
{
    ScriptedTransport transport;
    transport.chunks.append(QByteArray("+") + framePacket(QByteArray("O")
                                                          + QByteArray("hello").toHex())
                            + QByteArray("+") + framePacket(QByteArray("0102")));
    GdbRspClient client(transport);
    const QByteArray data = client.readMemory(0x1000, 2, 2);
    QCOMPARE(data, QByteArray("\x01\x02", 2));
    QCOMPARE(client.console(), QStringList{QStringLiteral("hello")});
    QCOMPARE(transport.written.size(), 3);
    QCOMPARE(transport.written.at(0), encodePacket(QByteArray("m1000,2")));
    QCOMPARE(transport.written.at(1), QByteArray("+"));
    QCOMPARE(transport.written.at(2), QByteArray("+"));

    ScriptedTransport errorTransport;
    errorTransport.chunks.append(QByteArray("+") + framePacket(QByteArray("E14")));
    GdbRspClient errorClient(errorTransport);
    QVERIFY(throwsKind([&] { errorClient.readMemory(0, 4, 4); }, RttErrorKind::RspRemote));
}

void TestDomain::rspClientRetriesAfterNak()
{
    ScriptedTransport transport;
    transport.chunks.append(QByteArray("-"));
    transport.chunks.append(QByteArray("+") + framePacket(QByteArray("0102")));
    GdbRspClient client(transport);
    QCOMPARE(client.readMemory(0x1000, 2, 2), QByteArray("\x01\x02", 2));
    QCOMPARE(transport.written.size(), 3);
    QCOMPARE(transport.written.at(0), transport.written.at(1));
    QCOMPARE(transport.written.at(2), QByteArray("+"));
}

void TestDomain::rspClientNaksBadServerChecksum()
{
    ScriptedTransport transport;
    transport.chunks.append(QByteArray("+") + QByteArray("$0102#00"));
    transport.chunks.append(QByteArray("+") + framePacket(QByteArray("0102")));
    GdbRspClient client(transport);
    QCOMPARE(client.readMemory(0x1000, 2, 2), QByteArray("\x01\x02", 2));
    QCOMPARE(transport.written.size(), 3);
    QCOMPARE(transport.written.at(1), QByteArray("-"));
    QCOMPARE(transport.written.at(2), QByteArray("+"));
}

void TestDomain::controlBlockSimpleLayout()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 128}, {QStringLiteral("trace"), 64}},
                                     {{QStringLiteral("cmd"), 32}});
    QCOMPARE(built.block.address, quint64(0x20000000));
    QCOMPARE(built.block.pointerSize, 4);
    QCOMPARE(built.block.bufferLayout, BufferLayout::Simple);
    QCOMPARE(built.block.up.size(), 2);
    QCOMPARE(built.block.down.size(), 1);
    QCOMPARE(built.block.up.at(0).index, 0);
    QCOMPARE(built.block.up.at(1).index, 1);
    QCOMPARE(built.block.down.at(0).index, 0);
    QCOMPARE(built.block.up.at(0).size, 128);
    QCOMPARE(built.block.down.at(0).direction, QStringLiteral("down"));
    QCOMPARE(readChannelName(*built.image, built.block.up.at(0)), QStringLiteral("log"));
    QCOMPARE(readChannelName(*built.image, built.block.down.at(0)), QStringLiteral("cmd"));

    // The simple layout puts the rings right after the descriptor table.
    const quint64 dataStart = 0x20000000 + 24 + 3 * 20;
    QCOMPARE(built.block.up.at(0).dataAddress, dataStart);
    QCOMPARE(built.block.up.at(1).dataAddress, dataStart + 128);
    QCOMPARE(built.block.down.at(0).dataAddress, dataStart + 192);
    QCOMPARE(built.block.up.at(0).wrOffAddress, quint64(0x20000000 + 24 + 12));
    QCOMPARE(built.block.up.at(0).rdOffAddress, quint64(0x20000000 + 24 + 16));

    const RttControlBlock resolved = resolveChannelNames(built.block, *built.image);
    QCOMPARE(resolved.up.at(1).name, QStringLiteral("trace"));
    QVERIFY(built.block.upChannel(1) != nullptr);
    QVERIFY(built.block.upChannel(5) == nullptr);
    QVERIFY(built.block.downChannel(0) != nullptr);

    BuiltImage prefixed =
        buildRttImage({{QStringLiteral("x"), 32}}, {}, 0x20000000, 4, BufferLayout::Simple, -1, 16);
    QCOMPARE(findControlBlock(prefixed.image->blob()).value(), 16);
    QVERIFY(findControlBlock(QByteArray(64, '\0')) == std::nullopt);
}

void TestDomain::controlBlockSegger64BitAndDetection()
{
    BuiltImage built = buildRttImage({{QStringLiteral("a"), 64}}, {{QStringLiteral("b"), 32}},
                                     0x20000000, 8, BufferLayout::Segger, 0x2000, 16);
    QCOMPARE(built.block.pointerSize, 8);
    QCOMPARE(built.block.bufferLayout, BufferLayout::Segger);
    QCOMPARE(built.block.address, quint64(0x20000010));
    QCOMPARE(built.block.up.at(0).dataAddress, quint64(0x20000010 + 24 + 2 * 32));
    QCOMPARE(readChannelName(*built.image, built.block.up.at(0)), QStringLiteral("a"));

    const RttControlBlock detected =
        detectControlBlock(built.image->blob().mid(16), 0x20000010);
    QCOMPARE(detected.pointerSize, 8);
    QCOMPARE(detected.bufferLayout, BufferLayout::Segger);
    QCOMPARE(detected.up.size(), 1);
    QCOMPARE(detected.down.size(), 1);
}

void TestDomain::controlBlockValidationFails()
{
    QVERIFY(throwsKind([] { parseControlBlock(QByteArray(10, '\0')); }, RttErrorKind::Layout));
    QVERIFY(throwsKind([] { parseControlBlock(QByteArray(24, '\0')); }, RttErrorKind::Layout));
    QVERIFY(throwsKind([] { parseControlBlock(rttIdField()); }, RttErrorKind::Layout));

    QByteArray tooMany = rttIdField();
    appendU32To(tooMany, 33);
    appendU32To(tooMany, 0);
    tooMany.append(QByteArray(32, '\0'));
    QVERIFY(throwsKind([&] { parseControlBlock(tooMany); }, RttErrorKind::Layout));

    BuiltImage built = buildRttImage({{QStringLiteral("log"), 64}}, {});
    const QByteArray valid = built.image->blob();

    QByteArray flags;
    appendU32To(flags, 0x01000000);
    QByteArray flagsBlob = valid;
    flagsBlob.replace(24 + 8, 4, flags);
    QVERIFY(throwsKind([&] { parseControlBlock(flagsBlob); }, RttErrorKind::Layout));

    QByteArray zero;
    appendU32To(zero, 0);
    QByteArray sizeBlob = valid;
    sizeBlob.replace(24 + 4, 4, zero);
    QVERIFY(throwsKind([&] { parseControlBlock(sizeBlob); }, RttErrorKind::Layout));

    QByteArray beyond;
    appendU32To(beyond, 1000);
    QByteArray wrBlob = valid;
    wrBlob.replace(24 + 12, 4, beyond);
    QVERIFY(throwsKind([&] { parseControlBlock(wrBlob); }, RttErrorKind::Layout));

    QByteArray nullName(4, '\0');
    QByteArray nameBlob = valid;
    nameBlob.replace(24, 4, nullName);
    QVERIFY(throwsKind([&] { parseControlBlock(nameBlob); }, RttErrorKind::Layout));

    BuiltImage two = buildRttImage({{QStringLiteral("a"), 32}, {QStringLiteral("b"), 32}}, {});
    QVERIFY(throwsKind([&] { parseControlBlock(two.image->blob().left(40)); },
                       RttErrorKind::Layout));
}

void TestDomain::ringArithmeticAndWrap()
{
    QCOMPARE(usedBytes(8, 3, 3), 0);
    QCOMPARE(usedBytes(8, 2, 6), 4);
    QCOMPARE(freeBytes(8, 6, 2), 3);
    QCOMPARE(freeBytes(8, 3, 3), 7);

    BuiltImage built = buildRttImage({{QStringLiteral("up"), 8}}, {});
    const RttChannel &up = built.block.up.at(0);
    built.image->fill(up.dataAddress, QByteArray("ABCDEFGH", 8));
    built.image->setU32(up.wrOffAddress, 2);
    built.image->setU32(up.rdOffAddress, 6);

    const UpRead read = readUpBuffer(up, *built.image);
    QCOMPARE(read.data, QByteArray("GHAB"));
    QCOMPARE(read.rdOff, quint32(2));
    QCOMPARE(read.wrOff, quint32(2));
    QCOMPARE(read.size, 8);

    const QPair<quint32, quint32> offsets = readOffsets(up, *built.image);
    QCOMPARE(offsets.first, quint32(2));
    QCOMPARE(offsets.second, quint32(6));

    const UpRead limited = readUpBuffer(up, *built.image, 2);
    QCOMPARE(limited.data, QByteArray("GH"));
    QCOMPARE(limited.rdOff, quint32(0));

    writeRdOff(up, *built.image, read.rdOff);
    QCOMPARE(built.image->u32(up.rdOffAddress), quint32(2));
}

void TestDomain::ringDownWriteTruncates()
{
    BuiltImage built = buildRttImage({}, {{QStringLiteral("down"), 8}});
    const RttChannel &down = built.block.down.at(0);
    built.image->setU32(down.wrOffAddress, 6);
    built.image->setU32(down.rdOffAddress, 6);

    DownWrite result = writeDownBuffer(down, *built.image, *built.image, QByteArray("XYZ"));
    QCOMPARE(result.written, 3);
    QCOMPARE(result.wrOff, quint32(1));
    QCOMPARE(result.rdOff, quint32(6));
    QVERIFY(!result.truncated());
    QCOMPARE(targetReadDown(*built.image, down), QByteArray("XYZ"));

    result = writeDownBuffer(down, *built.image, *built.image, QByteArray("12345"));
    QCOMPARE(result.written, 4);
    QVERIFY(result.truncated());

    result = writeDownBuffer(down, *built.image, *built.image, QByteArray("q"));
    QCOMPARE(result.written, 0);
    QVERIFY(result.truncated());

    QVERIFY_THROWS_EXCEPTION(std::invalid_argument,
        writeDownBuffer(down, *built.image, *built.image, QByteArray()));
    QCOMPARE(usedBytes(8, built.image->u32(down.wrOffAddress),
                       built.image->u32(down.rdOffAddress)),
             7);
}

void TestDomain::ringDirectionAndShortRead()
{
    BuiltImage built = buildRttImage({{QStringLiteral("up"), 8}}, {{QStringLiteral("down"), 8}});
    const RttChannel &up = built.block.up.at(0);
    const RttChannel &down = built.block.down.at(0);

    QVERIFY(throwsKind([&] { readUpBuffer(down, *built.image); }, RttErrorKind::Buffer));
    QVERIFY(throwsKind(
        [&] { writeDownBuffer(up, *built.image, *built.image, QByteArray("x")); },
        RttErrorKind::Buffer));

    built.image->fill(up.dataAddress, QByteArray("ABCDEFGH", 8));
    built.image->setU32(up.wrOffAddress, 2);
    built.image->setU32(up.rdOffAddress, 6);
    ShortReader reader(*built.image, up.dataAddress + 7);
    const UpRead read = readUpBuffer(up, reader);
    QCOMPARE(read.data, QByteArray("G"));
    QCOMPARE(read.rdOff, quint32(7));

    QVERIFY(throwsKind(
        [&] { readU32(*built.image, built.image->base() + static_cast<quint64>(built.image->size()) - 2); },
        RttErrorKind::Memory));
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, readUpBuffer(up, *built.image, -2));
}

// ---------------------------------------------------------------------------
// Application: facade, worker, polling, state machine
// ---------------------------------------------------------------------------

class TestApplication : public QObject {
    Q_OBJECT
private slots:
    void connectScanStreamAndStop();
    void writeDownAndPartial();
    void refusalsBeforeConnectAndState();
    void connectFailureSurfaces();
    void pollFailureStopsStreaming();
    void shutdownIdempotent();
};

void TestApplication::connectScanStreamAndStop()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 128}},
                                     {{QStringLiteral("cmd"), 64}});
    auto image = std::move(built.image);
    auto factory = std::make_unique<FakeSessionFactory>(image.get());
    FakeSessionFactory *factoryPtr = factory.get();
    RttService service(std::move(factory));
    RecordingListener listener;
    RttUnsubscribe unsubscribe = service.subscribe(&listener);

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), 2331).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return snapshot.connected && snapshot.state == RttState::Connected;
    }));
    QCOMPARE(factoryPtr->openCount(), 1);

    QVERIFY(service.scan(image->base(), 0x1000).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return snapshot.hasControlBlock;
    }));
    const RttSnapshot scanned = service.snapshot();
    QCOMPARE(scanned.upChannels.size(), 1);
    QCOMPARE(scanned.downChannels.size(), 1);
    QCOMPARE(scanned.upChannels.at(0).name, QStringLiteral("log"));
    QCOMPARE(scanned.downChannels.at(0).name, QStringLiteral("cmd"));
    QCOMPARE(scanned.controlBlock, image->base());
    QCOMPARE(scanned.pointerSize, 4);

    QCOMPARE(targetWriteUp(*image, built.block.up.at(0), QByteArray("hello")), 5);
    QVERIFY(service.startStreaming().ok());
    QVERIFY(waitUntil([&listener] { return listener.text() == QByteArray("hello"); }));
    QVERIFY(waitSnapshot(service,
                         [](const RttSnapshot &snapshot) { return snapshot.polls > 0; }));
    QCOMPARE(service.snapshot().rxBytes, quint64(5));
    QCOMPARE(image->u32(built.block.up.at(0).rdOffAddress), quint32(5));
    QVERIFY(listener.logMessages().contains(QStringLiteral("已连接 GDB Server 127.0.0.1:2331")));
    QVERIFY(listener.logMessages().contains(QStringLiteral("找到 RTT 控制块 0x20000000：1 个 up "
                                                           "通道，1 个 down 通道")));

    QVERIFY(service.stopStreaming().ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return !snapshot.streaming && snapshot.state == RttState::Connected;
    }));
    service.shutdown();
    QVERIFY(listener.logMessages().contains(QStringLiteral("已停止接收")));
    unsubscribe();
}

void TestApplication::writeDownAndPartial()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 64}},
                                     {{QStringLiteral("cmd"), 64}});
    auto image = std::move(built.image);
    RttService service(std::make_unique<FakeSessionFactory>(image.get()));

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), 2331).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) { return snapshot.connected; }));
    QVERIFY(service.scan(image->base(), 0x1000).ok());
    QVERIFY(waitSnapshot(service,
                         [](const RttSnapshot &snapshot) { return snapshot.hasControlBlock; }));

    QVERIFY(service.write(0, QByteArray("ping")).ok());
    QVERIFY(waitUntil([&] {
        return targetReadDown(*image, built.block.down.at(0)) == QByteArray("ping");
    }));
    QVERIFY(waitSnapshot(service,
                         [](const RttSnapshot &snapshot) { return snapshot.txBytes == 4; }));

    QVERIFY(service.write(0, QByteArray(60, 'x')).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return snapshot.txBytes == 63 && snapshot.hasError;
    }));
    QVERIFY(service.snapshot().error.contains(QStringLiteral("空间不足")));

    const RttRequestResult missing = service.write(3, QByteArray("x"));
    QCOMPARE(missing.status, RttRequestResult::Status::NoChannel);
    service.shutdown();
}

void TestApplication::refusalsBeforeConnectAndState()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 64}}, {});
    auto image = std::move(built.image);
    RttService service(std::make_unique<FakeSessionFactory>(image.get()));

    QCOMPARE(service.scan(image->base(), 0x1000).status,
             RttRequestResult::Status::NotConnected);
    QCOMPARE(service.startStreaming().status, RttRequestResult::Status::NotConnected);
    QCOMPARE(service.write(0, QByteArray("x")).status,
             RttRequestResult::Status::NotConnected);
    QCOMPARE(service.write(-1, QByteArray("x")).status,
             RttRequestResult::Status::InvalidArgument);
    QCOMPARE(service.write(0, QByteArray()).status, RttRequestResult::Status::InvalidArgument);
    QCOMPARE(service.connect(QString(), 2331).status,
             RttRequestResult::Status::InvalidArgument);
    QCOMPARE(service.connect(QStringLiteral("127.0.0.1"), 0).status,
             RttRequestResult::Status::InvalidArgument);
    QCOMPARE(service.scan(image->base(), 0).status,
             RttRequestResult::Status::InvalidArgument);
    QCOMPARE(service.scan(image->base(), MaxScanBytes + 1).status,
             RttRequestResult::Status::InvalidArgument);

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), 2331).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) { return snapshot.connected; }));
    QCOMPARE(service.startStreaming().status, RttRequestResult::Status::NotScanned);
    QCOMPARE(service.write(0, QByteArray("x")).status, RttRequestResult::Status::NotScanned);

    QVERIFY(service.disconnect().ok());
    QVERIFY(service.disconnect().ok()); // idempotent
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return !snapshot.connected && snapshot.state == RttState::Disconnected;
    }));
    service.shutdown();
    QCOMPARE(service.connect(QStringLiteral("127.0.0.1"), 2331).status,
             RttRequestResult::Status::Shutdown);
    QCOMPARE(service.scan(image->base(), 0x1000).status,
             RttRequestResult::Status::Shutdown);
    QCOMPARE(service.disconnect().status, RttRequestResult::Status::Shutdown);
}

void TestApplication::connectFailureSurfaces()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 64}}, {});
    auto image = std::move(built.image);
    auto factory = std::make_unique<FakeSessionFactory>(image.get());
    factory->setOpenError(QStringLiteral("拒绝连接"));
    RttService service(std::move(factory));

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), 2331).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return snapshot.state == RttState::Error;
    }));
    QVERIFY(service.snapshot().error.startsWith(
        QStringLiteral("连接 GDB Server 127.0.0.1:2331 失败：")));
    QVERIFY(!service.snapshot().connected);
    QVERIFY(service.disconnect().ok());
    service.shutdown();
}

void TestApplication::pollFailureStopsStreaming()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 64}},
                                     {{QStringLiteral("cmd"), 64}});
    auto image = std::move(built.image);
    auto factory = std::make_unique<FakeSessionFactory>(image.get());
    FakeSessionFactory *factoryPtr = factory.get();
    RttService service(std::move(factory));

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), 2331).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) { return snapshot.connected; }));
    QVERIFY(service.scan(image->base(), 0x1000).ok());
    QVERIFY(waitSnapshot(service,
                         [](const RttSnapshot &snapshot) { return snapshot.hasControlBlock; }));
    QVERIFY(service.startStreaming().ok());
    QVERIFY(waitSnapshot(service,
                         [](const RttSnapshot &snapshot) { return snapshot.streaming; }));
    QVERIFY(factoryPtr->lastSession() != nullptr);
    factoryPtr->lastSession()->failReads(QStringLiteral("读取失败"));

    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return snapshot.state == RttState::Error;
    }));
    QVERIFY(service.snapshot().error.contains(
        QStringLiteral("读取 up 通道失败，接收已停止")));
    QVERIFY(!service.snapshot().streaming);
    QVERIFY(!service.snapshot().connected);
    service.shutdown();
}

void TestApplication::shutdownIdempotent()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 64}}, {});
    auto image = std::move(built.image);
    RttService service(std::make_unique<FakeSessionFactory>(image.get()));
    service.shutdown();
    service.shutdown();
    service.shutdown();
    QCOMPARE(service.snapshot().state, RttState::Disconnected);
    QVERIFY(service.snapshot().upChannels.isEmpty());
    QVERIFY(!service.snapshot().connected);
}

// ---------------------------------------------------------------------------
// Integration: real QTcpSocket RSP client against a loopback fake GDB server
// ---------------------------------------------------------------------------

class TestIntegration : public QObject {
    Q_OBJECT
private slots:
    void loopbackScanStreamWrite();
    void connectionRefusedSurfaces();
};

void TestIntegration::loopbackScanStreamWrite()
{
    BuiltImage built = buildRttImage({{QStringLiteral("log"), 128}},
                                     {{QStringLiteral("cmd"), 64}});
    FakeGdbServer server(built.image.get());
    QVERIFY(server.start());

    RttService service(std::make_unique<GdbRttSessionFactory>(1000, 1000, 1024));
    RecordingListener listener;
    RttUnsubscribe unsubscribe = service.subscribe(&listener);

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), server.port()).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) { return snapshot.connected; },
                         5000));
    QVERIFY(service.scan(built.image->base(), 0x1000).ok());
    QVERIFY(waitSnapshot(service,
                         [](const RttSnapshot &snapshot) { return snapshot.hasControlBlock; },
                         5000));
    QCOMPARE(service.snapshot().upChannels.size(), 1);
    QCOMPARE(service.snapshot().upChannels.at(0).name, QStringLiteral("log"));
    QVERIFY(server.requests().contains(QStringLiteral("qSupported")));

    QCOMPARE(targetWriteUp(*built.image, built.block.up.at(0), QByteArray("rtt!")), 4);
    QVERIFY(service.startStreaming().ok());
    QVERIFY(waitUntil([&listener] { return listener.text() == QByteArray("rtt!"); }, 5000));

    QVERIFY(service.write(0, QByteArray("ping")).ok());
    QVERIFY(waitUntil([&] {
        return targetReadDown(*built.image, built.block.down.at(0)) == QByteArray("ping");
    }, 5000));

    QVERIFY(service.stopStreaming().ok());
    QVERIFY(service.disconnect().ok());
    QVERIFY(service.disconnect().ok()); // idempotent
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return !snapshot.connected && snapshot.state == RttState::Disconnected;
    }));
    service.shutdown();
    server.stop();
    unsubscribe();
}

void TestIntegration::connectionRefusedSurfaces()
{
    quint16 port = 0;
    {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        port = probe.serverPort();
    }
    RttService service(std::make_unique<GdbRttSessionFactory>(500, 500, 1024));
    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), port).ok());
    QVERIFY(waitSnapshot(service, [](const RttSnapshot &snapshot) {
        return snapshot.state == RttState::Error;
    }, 5000));
    QVERIFY(service.snapshot().error.contains(QStringLiteral("连接 GDB Server")));
    service.shutdown();
}

// ---------------------------------------------------------------------------
// Bridge: bounded queue and overflow policy
// ---------------------------------------------------------------------------

class TestBridge : public QObject {
    Q_OBJECT
private slots:
    void overflowEvictsDataFirst();
    void snapshotSurvivesDataOverflow();
};

void TestBridge::overflowEvictsDataFirst()
{
    RttBridge bridge(nullptr, 4, 60000);
    QVector<int> channels;
    connect(&bridge, &RttBridge::dataArrived, this,
            [&channels](const RttDataEvent &event) { channels.append(event.channel); });
    for (int i = 0; i < 10; ++i) {
        bridge.onData(RttDataEvent{i, 0, QByteArray(1, 'a')});
    }
    QCOMPARE(bridge.pending(), 4);
    QCOMPARE(bridge.dropped(), 6);
    QMetaObject::invokeMethod(&bridge, "flush", Qt::DirectConnection);
    QCOMPARE(channels.size(), 4);
    QCOMPARE(channels.first(), 6);
    QCOMPARE(channels.last(), 9);
}

void TestBridge::snapshotSurvivesDataOverflow()
{
    RttBridge bridge(nullptr, 2, 60000);
    int snapshots = 0;
    int dataEvents = 0;
    connect(&bridge, &RttBridge::snapshotChanged, this,
            [&snapshots](const RttSnapshot &) { ++snapshots; });
    connect(&bridge, &RttBridge::dataArrived, this,
            [&dataEvents](const RttDataEvent &) { ++dataEvents; });
    RttSnapshot snapshot;
    snapshot.revision = 1;
    bridge.onData(RttDataEvent{0, 0, QByteArray("a")});
    bridge.onSnapshot(snapshot);
    bridge.onData(RttDataEvent{1, 0, QByteArray("b")}); // evicts the first data event
    QCOMPARE(bridge.pending(), 2);
    QCOMPARE(bridge.dropped(), 1);
    QMetaObject::invokeMethod(&bridge, "flush", Qt::DirectConnection);
    QCOMPARE(snapshots, 1);
    QCOMPARE(dataEvents, 1);
}

// ---------------------------------------------------------------------------
// Presentation: offscreen smoke with a fake facade
// ---------------------------------------------------------------------------

namespace {

/// In-memory ``RttApi`` for the GUI tests - no threads, no sockets.
class FakeRttApi final : public RttApi {
public:
    RttSnapshot state;
    QVector<RttChannelInfo> configuredUp;
    QVector<RttChannelInfo> configuredDown;
    QVector<QPair<int, QByteArray>> writes;
    QStringList requests;
    int shutdowns = 0;

    RttRequestResult connect(const QString &host, int port) override
    {
        requests.append(QStringLiteral("connect"));
        const QString canonical = host.trimmed();
        if (canonical.isEmpty()) {
            return RttRequestResult::failure(RttRequestResult::Status::InvalidArgument,
                                             QStringLiteral("GDB Server 地址不能为空"));
        }
        if (port < 1 || port > 65535) {
            return RttRequestResult::failure(
                RttRequestResult::Status::InvalidArgument,
                QStringLiteral("GDB Server 端口必须是 1..65535 的整数，收到 %1").arg(port));
        }
        state.host = canonical;
        state.port = port;
        state.connected = true;
        state.state = RttState::Connected;
        state.hasError = false;
        state.error.clear();
        publish();
        return RttRequestResult::success();
    }

    RttRequestResult disconnect() override
    {
        requests.append(QStringLiteral("disconnect"));
        state.connected = false;
        state.streaming = false;
        state.hasControlBlock = false;
        state.upChannels.clear();
        state.downChannels.clear();
        state.state = RttState::Disconnected;
        state.hasError = false;
        state.error.clear();
        publish();
        return RttRequestResult::success();
    }

    RttRequestResult scan(quint64 start, int size) override
    {
        requests.append(QStringLiteral("scan"));
        if (size < 1 || size > MaxScanBytes) {
            return RttRequestResult::failure(RttRequestResult::Status::InvalidArgument,
                                             QStringLiteral("扫描大小不合理"));
        }
        if (!state.connected) {
            return RttRequestResult::failure(RttRequestResult::Status::NotConnected,
                                             QStringLiteral("还没有连接 GDB Server"));
        }
        state.upChannels = configuredUp;
        state.downChannels = configuredDown;
        state.hasControlBlock = true;
        state.controlBlock = start;
        state.pointerSize = 4;
        state.state = RttState::Connected;
        state.hasError = false;
        state.error.clear();
        publish();
        return RttRequestResult::success();
    }

    RttRequestResult startStreaming() override
    {
        requests.append(QStringLiteral("start"));
        if (!state.connected) {
            return RttRequestResult::failure(RttRequestResult::Status::NotConnected,
                                             QStringLiteral("还没有连接 GDB Server"));
        }
        if (!state.hasControlBlock) {
            return RttRequestResult::failure(
                RttRequestResult::Status::NotScanned,
                QStringLiteral("还没有扫描到 RTT 控制块（先点「扫描」）"));
        }
        state.streaming = true;
        state.state = RttState::Streaming;
        publish();
        return RttRequestResult::success();
    }

    RttRequestResult stopStreaming() override
    {
        requests.append(QStringLiteral("stop"));
        state.streaming = false;
        if (state.connected) {
            state.state = RttState::Connected;
        }
        publish();
        return RttRequestResult::success();
    }

    RttRequestResult write(int channel, const QByteArray &data) override
    {
        requests.append(QStringLiteral("write"));
        if (channel < 0) {
            return RttRequestResult::failure(RttRequestResult::Status::InvalidArgument,
                                             QStringLiteral("通道号必须是非负整数"));
        }
        if (data.isEmpty()) {
            return RttRequestResult::failure(RttRequestResult::Status::InvalidArgument,
                                             QStringLiteral("发送内容不能为空"));
        }
        if (!state.connected) {
            return RttRequestResult::failure(RttRequestResult::Status::NotConnected,
                                             QStringLiteral("还没有连接 GDB Server"));
        }
        if (!state.hasControlBlock) {
            return RttRequestResult::failure(
                RttRequestResult::Status::NotScanned,
                QStringLiteral("还没有扫描到 RTT 控制块（先点「扫描」）"));
        }
        bool found = false;
        for (const RttChannelInfo &info : state.downChannels) {
            if (info.index == channel) {
                found = true;
                break;
            }
        }
        if (!found) {
            return RttRequestResult::failure(RttRequestResult::Status::NoChannel,
                                             QStringLiteral("没有 down 通道 %1").arg(channel));
        }
        writes.append({channel, data});
        return RttRequestResult::success();
    }

    RttSnapshot snapshot() const override { return state; }

    RttUnsubscribe subscribe(RttListener *listener) override
    {
        listeners.append(listener);
        return [this, listener]() { listeners.removeAll(listener); };
    }

    void shutdown(int timeoutMs) override
    {
        Q_UNUSED(timeoutMs);
        ++shutdowns;
    }

private:
    void publish()
    {
        ++state.revision;
        for (RttListener *listener : listeners) {
            listener->onSnapshot(state);
        }
    }

    QVector<RttListener *> listeners;
};

class FakeHost final : public IToolHost {
public:
    struct Stored {
        PaneSpec spec;
        QWidget *widget = nullptr;
    };

    QWidget container;
    QVector<Stored> panes;
    QStringList errors;
    QStringList logs;
    ServiceRegistry registry;

    void addPane(const PaneSpec &pane) override
    {
        QWidget *widget = pane.create(&container);
        panes.append(Stored{pane, widget});
        if (widget != nullptr) {
            widget->setParent(&container);
        }
    }

    void removePane(const QString &id) override
    {
        for (int i = 0; i < panes.size(); ++i) {
            if (panes.at(i).spec.id == id) {
                delete panes.at(i).widget;
                panes.removeAt(i);
                return;
            }
        }
    }

    void setPaneTitle(const QString &id, const QString &title) override
    {
        Q_UNUSED(id);
        Q_UNUSED(title);
    }

    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override { return QDir::tempPath(); }
    ServiceRegistry &services() override { return registry; }
};

} // namespace

class TestGui : public QObject {
    Q_OBJECT
private slots:
    void paneConnectScanSend();
    void paneTerminalTextHexAndFilter();
    void paneErrorAndOverflow();
    void paneRejectsBadInput();
    void moduleActivateDeactivate();
};

void TestGui::paneConnectScanSend()
{
    FakeRttApi api;
    api.configuredUp = {{0, QStringLiteral("up"), QStringLiteral("log"), 128}};
    api.configuredDown = {{3, QStringLiteral("down"), QStringLiteral("cmd"), 64}};
    RttPane pane(&api);

    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("rtt-host"))->text(),
             QStringLiteral("127.0.0.1"));
    QCOMPARE(pane.findChild<QSpinBox *>(QStringLiteral("rtt-port"))->value(), 2331);

    pane.findChild<QPushButton *>(QStringLiteral("rtt-connect"))->click();
    QVERIFY(api.requests.contains(QStringLiteral("connect")));
    pane.applySnapshot(api.snapshot());
    QCOMPARE(pane.findChild<QLabel *>(QStringLiteral("rtt-status"))->text(),
             QStringLiteral("已连接"));
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("rtt-scan"))->isEnabled());

    pane.findChild<QPushButton *>(QStringLiteral("rtt-scan"))->click();
    QVERIFY(api.requests.contains(QStringLiteral("scan")));
    pane.applySnapshot(api.snapshot());

    auto *table = pane.findChild<QTableWidget *>(QStringLiteral("rtt-channel-table"));
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("上行"));
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("log"));
    QCOMPARE(table->item(1, 1)->text(), QStringLiteral("3"));
    QCOMPARE(table->item(1, 3)->text(), QStringLiteral("64"));

    auto *stream = pane.findChild<QPushButton *>(QStringLiteral("rtt-stream"));
    QVERIFY(stream->isEnabled());
    QCOMPARE(stream->text(), QStringLiteral("开始接收"));
    stream->click();
    QVERIFY(api.requests.contains(QStringLiteral("start")));
    pane.applySnapshot(api.snapshot());
    QCOMPARE(stream->text(), QStringLiteral("停止接收"));

    QCOMPARE(pane.findChild<QSpinBox *>(QStringLiteral("rtt-send-channel"))->value(), 3);
    pane.findChild<QLineEdit *>(QStringLiteral("rtt-send-edit"))->setText(QStringLiteral("abc"));
    pane.findChild<QPushButton *>(QStringLiteral("rtt-send"))->click();
    QCOMPARE(api.writes.size(), 1);
    QCOMPARE(api.writes.at(0).first, 3);
    QCOMPARE(api.writes.at(0).second, QByteArray("abc"));
}

void TestGui::paneTerminalTextHexAndFilter()
{
    FakeRttApi api;
    RttPane pane(&api);
    auto *terminal = pane.findChild<QPlainTextEdit *>(QStringLiteral("rtt-terminal"));
    QCOMPARE(terminal->maximumBlockCount(), RttPane::MaxTerminalBlocks);

    pane.applyData(RttDataEvent{0, 1700000000000000000LL, QByteArray("hello\n")});
    QVERIFY(terminal->toPlainText().contains(QStringLiteral("hello")));

    auto *display = pane.findChild<QComboBox *>(QStringLiteral("rtt-display-format"));
    display->setCurrentIndex(1);
    QVERIFY(terminal->toPlainText().contains(QStringLiteral("68 65 6C 6C 6F")));
    pane.applyData(RttDataEvent{0, 1700000000000000000LL, QByteArray("\x01\x02\xff", 3)});
    QVERIFY(terminal->toPlainText().contains(QStringLiteral("01 02 FF")));

    display->setCurrentIndex(0);
    api.state.upChannels = {{0, QStringLiteral("up"), QStringLiteral("a"), 64},
                            {1, QStringLiteral("up"), QStringLiteral("b"), 64}};
    api.state.hasControlBlock = true;
    pane.applySnapshot(api.state);
    auto *filter = pane.findChild<QComboBox *>(QStringLiteral("rtt-display-channel"));
    QCOMPARE(filter->count(), 3);
    filter->setCurrentIndex(filter->findData(1));
    QCOMPARE(filter->currentData().toInt(), 1);

    pane.applyData(RttDataEvent{0, 1700000000000000000LL, QByteArray("zero")});
    QVERIFY(!terminal->toPlainText().contains(QStringLiteral("zero")));
    pane.applyData(RttDataEvent{1, 1700000000000000000LL, QByteArray("one")});
    QVERIFY(terminal->toPlainText().contains(QStringLiteral("one")));
}

void TestGui::paneErrorAndOverflow()
{
    FakeRttApi api;
    RttPane pane(&api);
    auto *error = pane.findChild<QLabel *>(QStringLiteral("rtt-error"));
    QVERIFY(error->isHidden());

    RttSnapshot snapshot = api.state;
    snapshot.state = RttState::Error;
    snapshot.hasError = true;
    snapshot.error = QStringLiteral("boom");
    pane.applySnapshot(snapshot);
    QVERIFY(!error->isHidden());
    QCOMPARE(error->text(), QStringLiteral("boom"));

    snapshot.hasError = false;
    snapshot.error.clear();
    snapshot.state = RttState::Connected;
    pane.applySnapshot(snapshot);
    QVERIFY(error->isHidden());

    pane.showOverflow(7);
    auto *notice = pane.findChild<QLabel *>(QStringLiteral("rtt-notice"));
    QVERIFY(!notice->isHidden());
    QVERIFY(notice->text().contains(QStringLiteral("7")));
}

void TestGui::paneRejectsBadInput()
{
    FakeRttApi api;
    RttPane pane(&api);
    auto *error = pane.findChild<QLabel *>(QStringLiteral("rtt-error"));

    // The scan button is disabled while disconnected (parity with the Python
    // pane); the slot itself still refuses and reports through the label.
    QVERIFY(!pane.findChild<QPushButton *>(QStringLiteral("rtt-scan"))->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(&pane, "onScanClicked", Qt::DirectConnection));
    QVERIFY(!error->isHidden());
    QCOMPARE(error->text(), QStringLiteral("还没有连接 GDB Server"));

    QVERIFY(api.connect(QStringLiteral("127.0.0.1"), 2331).ok());
    pane.applySnapshot(api.snapshot());
    pane.findChild<QLineEdit *>(QStringLiteral("rtt-scan-start"))->clear();
    pane.findChild<QPushButton *>(QStringLiteral("rtt-scan"))->click();
    QVERIFY(error->text().contains(QStringLiteral("扫描起始地址不能为空")));

    api.configuredDown = {{0, QStringLiteral("down"), QStringLiteral("cmd"), 64}};
    QVERIFY(api.scan(0x20000000, 0x1000).ok());
    pane.applySnapshot(api.snapshot());
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("rtt-send"))->isEnabled());

    auto *format = pane.findChild<QComboBox *>(QStringLiteral("rtt-send-format"));
    format->setCurrentIndex(1);
    pane.findChild<QLineEdit *>(QStringLiteral("rtt-send-edit"))->setText(QStringLiteral("zz"));
    pane.findChild<QPushButton *>(QStringLiteral("rtt-send"))->click();
    QVERIFY(error->text().startsWith(QStringLiteral("发送失败：")));
    QVERIFY(error->text().contains(QStringLiteral("invalid hex")));
}

void TestGui::moduleActivateDeactivate()
{
    FakeHost host;
    auto module = egt::createRttModule();
    QCOMPARE(module->id(), QStringLiteral("rtt"));
    QCOMPARE(module->title(), QStringLiteral("RTT 终端"));

    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.at(0).spec.id, QStringLiteral("rtt.main"));
    QVERIFY(host.panes.at(0).widget != nullptr);
    auto *pane = qobject_cast<RttPane *>(host.panes.at(0).widget);
    QVERIFY(pane != nullptr);
    // Activation adds the pane; it never opens a socket by itself.
    QVERIFY(!pane->snapshot().connected);
    QCOMPARE(pane->snapshot().state, RttState::Disconnected);

    module->deactivate();
    QVERIFY(host.panes.isEmpty());
    module->deactivate();
    QVERIFY(host.panes.isEmpty());

    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    module->deactivate();
    QVERIFY(host.panes.isEmpty());
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    int status = 0;
    {
        TestDomain test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        TestApplication test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        TestIntegration test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        TestBridge test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        TestGui test;
        status |= QTest::qExec(&test, argc, argv);
    }
    return status;
}

#include "tst_rtt.moc"
