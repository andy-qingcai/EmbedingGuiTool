#include "tools/blebridge/application/BleBridgeMessages.h"
#include "tools/blebridge/application/BleBridgeRuntime.h"
#include "tools/blebridge/application/BleBridgeService.h"
#include "tools/blebridge/application/BleBridgeTypes.h"
#include "tools/blebridge/domain/FrameCodec.h"
#include "tools/blebridge/domain/Protocol.h"
#include "tools/blebridge/domain/RequestTracker.h"
#include "tools/blebridge/infrastructure/SerialSourceTransport.h"
#include "tools/blebridge/module.h"
#include "tools/blebridge/presentation/BleBridgeBridge.h"
#include "tools/blebridge/presentation/BleBridgePane.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QHash>
#include <QLabel>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <functional>
#include <memory>

using namespace egt;
using namespace egt::blebridge;

namespace {

const QByteArray kAddress = QByteArray::fromHex("E07ACC22AC90"); // display order

QByteArray u16le(quint16 value)
{
    QByteArray out;
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
    return out;
}

QByteArray frameBytes(quint8 cmd, quint8 seq, const QByteArray &payload = {})
{
    QByteArray frame;
    QString error;
    if (!proto::encodeFrame(cmd, seq, payload, &frame, &error)) {
        return {};
    }
    return frame;
}

proto::Frame decodeSingle(const QByteArray &bytes)
{
    proto::StreamParser parser;
    const QVector<proto::Frame> frames = parser.feed(bytes);
    return frames.isEmpty() ? proto::Frame{} : frames.first();
}

bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 4000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return true;
}

QByteArray waitForOutbound(BleBridgeRuntime &runtime, int timeoutMs = 4000)
{
    QByteArray frame;
    if (!waitFor(
            [&runtime, &frame]() {
                QVector<QByteArray> frames;
                runtime.takeOutbound(&frames);
                if (frames.isEmpty()) {
                    return false;
                }
                frame = frames.first();
                return true;
            },
            timeoutMs)) {
        return {};
    }
    return frame;
}

/// One session source, entirely in memory. `inject` and `publishSessions`
/// simulate the serial worker thread by calling listeners directly.
class FakeRawSource final : public egt::IRawSource {
public:
    QList<egt::SourceSessionInfo> sourceSessions() const override
    {
        QMutexLocker locker(&m_mutex);
        return m_sessions.values();
    }

    QString openSession(const egt::SourceOpenRequest &request, QString *error) override
    {
        QMutexLocker locker(&m_mutex);
        ++openCalls;
        openRequests.append(request);
        if (failOpen) {
            if (error != nullptr) {
                *error = openError;
            }
            return {};
        }
        egt::SourceSessionInfo info;
        info.id = nextSessionId;
        info.endpoint = request.endpoint;
        info.baudRate = request.baudRate;
        info.state = egt::SourceState::Open;
        m_sessions.insert(info.id, info);
        return info.id;
    }

    void closeSession(const QString &sessionId) override
    {
        QMutexLocker locker(&m_mutex);
        closedSessions.append(sessionId);
        m_sessions.remove(sessionId);
    }

    qint64 send(const QString &sessionId, const QByteArray &bytes, QString *error) override
    {
        QMutexLocker locker(&m_mutex);
        if (!m_sessions.contains(sessionId)) {
            if (error != nullptr) {
                *error = QStringLiteral("会话不存在：%1").arg(sessionId);
            }
            return -1;
        }
        sent.append(qMakePair(sessionId, bytes));
        return bytes.size();
    }

    bool isEndpointBusy(const QString &endpoint) const override
    {
        QMutexLocker locker(&m_mutex);
        for (const egt::SourceSessionInfo &info : m_sessions) {
            if (info.endpoint == endpoint) {
                return true;
            }
        }
        return false;
    }

    void subscribe(egt::IRawSourceListener *listener) override
    {
        QMutexLocker locker(&m_mutex);
        if (!m_listeners.contains(listener)) {
            m_listeners.append(listener);
        }
    }

    void unsubscribe(egt::IRawSourceListener *listener) override
    {
        QMutexLocker locker(&m_mutex);
        m_listeners.removeAll(listener);
    }

    void shutdown() override
    {
        QMutexLocker locker(&m_mutex);
        m_listeners.clear();
        m_sessions.clear();
    }

    void addSession(const QString &id, const QString &endpoint, egt::SourceState state)
    {
        QMutexLocker locker(&m_mutex);
        egt::SourceSessionInfo info;
        info.id = id;
        info.endpoint = endpoint;
        info.baudRate = 921600;
        info.state = state;
        m_sessions.insert(id, info);
    }

    void setSessionState(const QString &id, egt::SourceState state)
    {
        QMutexLocker locker(&m_mutex);
        auto found = m_sessions.find(id);
        if (found != m_sessions.end()) {
            found->state = state;
        }
    }

    void inject(const QString &sessionId, const QByteArray &bytes)
    {
        QList<egt::IRawSourceListener *> listeners;
        {
            QMutexLocker locker(&m_mutex);
            listeners = m_listeners;
        }
        for (egt::IRawSourceListener *listener : listeners) {
            egt::RawChunk chunk;
            chunk.sessionId = sessionId;
            chunk.bytes = bytes;
            chunk.sequence = ++injectedChunks;
            listener->onRawChunk(chunk);
        }
    }

    void publishSessions()
    {
        QList<egt::IRawSourceListener *> listeners;
        QList<egt::SourceSessionInfo> sessions;
        {
            QMutexLocker locker(&m_mutex);
            listeners = m_listeners;
            sessions = m_sessions.values();
        }
        for (egt::IRawSourceListener *listener : listeners) {
            listener->onSourceSessions(sessions);
        }
    }

    QVector<QByteArray> sentFrames() const
    {
        QMutexLocker locker(&m_mutex);
        QVector<QByteArray> frames;
        frames.reserve(sent.size());
        for (const auto &entry : sent) {
            frames.append(entry.second);
        }
        return frames;
    }

    int listenerCount() const
    {
        QMutexLocker locker(&m_mutex);
        return int(m_listeners.size());
    }

    QList<QString> takeClosedSessions()
    {
        QMutexLocker locker(&m_mutex);
        QList<QString> closed = closedSessions;
        closedSessions.clear();
        return closed;
    }

    mutable QMutex m_mutex;
    QHash<QString, egt::SourceSessionInfo> m_sessions;
    QList<egt::IRawSourceListener *> m_listeners;
    QVector<QPair<QString, QByteArray>> sent;
    QList<egt::SourceOpenRequest> openRequests;
    QList<QString> closedSessions;
    QString nextSessionId = QStringLiteral("serial-1");
    QString openError = QStringLiteral("端口被占用");
    bool failOpen = false;
    int openCalls = 0;
    quint64 injectedChunks = 0;
};

class FakeHost final : public egt::IToolHost {
public:
    struct PaneRecord {
        QString id;
        QString title;
        std::function<QWidget *(QWidget *)> create;
    };

    void addPane(const egt::PaneSpec &pane) override
    {
        panes.append({pane.id, pane.title, pane.create});
    }
    void removePane(const QString &) override {}
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override { return workspacePath; }
    egt::ServiceRegistry &services() override { return registry; }

    egt::ServiceRegistry registry;
    QVector<PaneRecord> panes;
    QStringList errors;
    QStringList logs;
    QString workspacePath;
};

} // namespace

class TestBleBridge : public QObject {
    Q_OBJECT

private slots:
    // ---- domain: frame layer ------------------------------------------------
    void crcGoldenVector();
    void encodeFrameGoldenBytes();
    void encodeFrameRejectsOversize();
    void frameRoundTrip();
    void parserHandlesArbitraryChunking();
    void parserSlidesPastGarbage();
    void parserResyncsAfterCrcFailure();
    void parserRejectsOversizeLength();

    // ---- domain: payload codecs --------------------------------------------
    void requestPayloadBuilders();
    void addressAndUuidHelpers();
    void parseScanEventDecodesAdvertisement();
    void parseScanEventRejectsMalformedPayloads();
    void parseConnDiscMtuGattxDebug();
    void parseResponsePayload();

    // ---- domain: request correlation ---------------------------------------
    void requestTrackerCorrelatesBySeq();
    void requestTrackerExpiresAndBounds();

    // ---- application: worker ------------------------------------------------
    void runtimeCorrelatesResponse();
    void runtimeTimesOutAnUnansweredRequest();

    // ---- infrastructure: bounded queue -------------------------------------
    void transportBoundedQueueDropsOldest();
    void transportIgnoresOtherSessions();

    // ---- integration through the fake source -------------------------------
    void serviceScanConnectNotification();
    void serviceOpensSessionsOnlyOnRequest();
    void serviceReportsSessionLoss();

    // ---- presentation / module ---------------------------------------------
    void bridgeCoalescesSnapshots();
    void moduleActivateCreatesPaneWithoutHardware();
};

// ---------------------------------------------------------------------------
// domain: frame layer
// ---------------------------------------------------------------------------

void TestBleBridge::crcGoldenVector()
{
    QCOMPARE(proto::crc16CcittFalse(QByteArrayLiteral("123456789")), quint16(0x29B1));
    QCOMPARE(proto::crc16CcittFalse(QByteArray()), quint16(0xFFFF));
}

void TestBleBridge::encodeFrameGoldenBytes()
{
    // Vectors produced by host/src/blebridge/framing.py (v1.4.2 contract).
    QCOMPARE(frameBytes(0x01, 1), QByteArray::fromHex("55000001011f3e"));
    QCOMPARE(frameBytes(0x03, 7, u16le(8000)), QByteArray::fromHex("5502000307401f9e74"));
    QCOMPARE(frameBytes(0xFC, 0xFE, QByteArray()), QByteArray::fromHex("550000fcfe7245"));
}

void TestBleBridge::encodeFrameRejectsOversize()
{
    QByteArray out = QByteArrayLiteral("unchanged");
    QString error;
    QVERIFY(!proto::encodeFrame(0x09, 1, QByteArray(proto::kMaxPayload + 1, 'x'), &out, &error));
    QCOMPARE(out, QByteArrayLiteral("unchanged"));
    QVERIFY(!error.isEmpty());

    QByteArray exact;
    QVERIFY(proto::encodeFrame(0x09, 1, QByteArray(proto::kMaxPayload, 'x'), &exact, &error));
    QCOMPARE(exact.size(), proto::kFrameOverhead + proto::kMaxPayload);
}

void TestBleBridge::frameRoundTrip()
{
    const QVector<QPair<int, QByteArray>> payloads = {
        {0, QByteArray()},
        {1, QByteArrayLiteral("A")},
        {64, QByteArray(64, '\x5a')},
        {512, QByteArray(512, '\xa5')},
    };
    for (const auto &entry : payloads) {
        const QByteArray wire = frameBytes(0x01, 0x42, entry.second);
        proto::StreamParser parser;
        const QVector<proto::Frame> frames = parser.feed(wire);
        QCOMPARE(frames.size(), 1);
        QCOMPARE(int(frames.first().cmd), 0x01);
        QCOMPARE(int(frames.first().seq), 0x42);
        QCOMPARE(frames.first().payload, entry.second);
        QCOMPARE(parser.counters().framesOk, quint64(1));
        QCOMPARE(parser.counters().bytesFed,
                 quint64(proto::kFrameOverhead + entry.second.size()));
        QCOMPARE(parser.counters().bytesDropped, quint64(0));
    }
}

void TestBleBridge::parserHandlesArbitraryChunking()
{
    const QByteArray stream = frameBytes(0x01, 1) + frameBytes(0x04, 2)
        + frameBytes(0x0C, 3, u16le(0x180D));
    proto::StreamParser whole;
    const QVector<proto::Frame> wholeFrames = whole.feed(stream);
    proto::StreamParser bytes;
    QVector<proto::Frame> byteFrames;
    for (char byte : stream) {
        const QByteArray single(1, byte);
        const QVector<proto::Frame> decoded = bytes.feed(single);
        for (const proto::Frame &frame : decoded) {
            byteFrames.append(frame);
        }
    }
    QCOMPARE(wholeFrames.size(), 3);
    QCOMPARE(byteFrames.size(), 3);
    for (int index = 0; index < wholeFrames.size(); ++index) {
        QCOMPARE(int(byteFrames.at(index).cmd), int(wholeFrames.at(index).cmd));
        QCOMPARE(int(byteFrames.at(index).seq), int(wholeFrames.at(index).seq));
        QCOMPARE(byteFrames.at(index).payload, wholeFrames.at(index).payload);
    }
    QCOMPARE(bytes.counters().bytesDropped, quint64(0));
}

void TestBleBridge::parserSlidesPastGarbage()
{
    proto::StreamParser parser;
    QByteArray stream = QByteArray::fromHex("0011");
    stream += frameBytes(0x01, 1);
    const QVector<proto::Frame> frames = parser.feed(stream);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(parser.counters().framesOk, quint64(1));
    QCOMPARE(parser.counters().bytesDropped, quint64(2));
    QCOMPARE(parser.counters().resyncs, quint64(0));
    QCOMPARE(parser.counters().bytesFed, quint64(stream.size()));
}

void TestBleBridge::parserResyncsAfterCrcFailure()
{
    QByteArray corrupt = frameBytes(0x01, 1);
    corrupt[corrupt.size() - 1] = static_cast<char>(corrupt.at(corrupt.size() - 1) ^ 0xFF);
    const QByteArray good = frameBytes(0x04, 2);
    proto::StreamParser parser;
    const QVector<proto::Frame> frames = parser.feed(corrupt + good);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(int(frames.first().cmd), 0x04);
    QCOMPARE(parser.counters().framesOk, quint64(1));
    QCOMPARE(parser.counters().crcErrors, quint64(1));
    QCOMPARE(parser.counters().resyncs, quint64(1));
    QCOMPARE(parser.counters().bytesDropped, quint64(corrupt.size()));
}

void TestBleBridge::parserRejectsOversizeLength()
{
    QByteArray bad;
    bad.append(char(0x55));
    bad.append(char(0xFF));
    bad.append(char(0xFF));
    const QByteArray good = frameBytes(0x01, 9);
    proto::StreamParser parser;
    const QVector<proto::Frame> frames = parser.feed(bad + good);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(parser.counters().resyncs, quint64(1));
    QCOMPARE(parser.counters().bytesDropped, quint64(3));
    QCOMPARE(parser.counters().crcErrors, quint64(0));
}

// ---------------------------------------------------------------------------
// domain: payload codecs
// ---------------------------------------------------------------------------

void TestBleBridge::requestPayloadBuilders()
{
    QCOMPARE(proto::pingPayload(), QByteArray());
    QCOMPARE(proto::scanStartPayload(8000), QByteArray::fromHex("401f"));
    QCOMPARE(proto::scanStartPayload(0), QByteArray::fromHex("0000"));
    QCOMPARE(proto::scanStopPayload(), QByteArray());

    QCOMPARE(proto::connectPayload(0x00, kAddress), QByteArray::fromHex("00e07acc22ac90"));
    QCOMPARE(proto::connectPayload(0x01, kAddress), QByteArray::fromHex("01e07acc22ac90"));
    QCOMPARE(proto::connectByNamePayload(QStringLiteral("PEN")),
             QByteArray::fromHex("0250454e"));
    QCOMPARE(proto::connectPayload(0x00, QByteArray(5, '\0')), QByteArray());

    QCOMPARE(proto::disconnectPayload(), QByteArray());
    QCOMPARE(proto::disconnectPayload(0x01, kAddress), QByteArray::fromHex("01e07acc22ac90"));

    QCOMPARE(proto::gattReadPayload(0x2A37), QByteArray::fromHex("372a"));
    QCOMPARE(proto::gattWritePayload(0x2A37, QByteArray::fromHex("0102"), true),
             QByteArray::fromHex("00372a0102"));
    QCOMPARE(proto::gattWritePayload(0x2A37, QByteArray::fromHex("0102"), false),
             QByteArray::fromHex("01372a0102"));
    QCOMPARE(proto::gattWritePayload(0x2A37, QByteArray(), true),
             QByteArray::fromHex("00372a"));

    QCOMPARE(proto::subscribePayload(0x2A37), QByteArray::fromHex("372a"));
    QCOMPARE(proto::unsubscribePayload(0x2A37), QByteArray::fromHex("372a"));

    QCOMPARE(proto::discSvcPayload(0), QByteArray());
    QCOMPARE(proto::discSvcPayload(0x180D), QByteArray::fromHex("0d18"));
    QCOMPARE(proto::resetPayload(), QByteArray());
}

void TestBleBridge::addressAndUuidHelpers()
{
    bool ok = false;
    QCOMPARE(proto::parseAddress(QStringLiteral("E0:7A:CC:22:AC:90"), &ok), kAddress);
    QVERIFY(ok);
    QCOMPARE(proto::parseAddress(QStringLiteral("e07acc22ac90"), &ok), kAddress);
    QVERIFY(ok);
    QCOMPARE(proto::parseAddress(QStringLiteral("E0-7A-CC-22-AC-90"), &ok), kAddress);
    QVERIFY(ok);
    proto::parseAddress(QStringLiteral("E0:7A"), &ok);
    QVERIFY(!ok);
    proto::parseAddress(QStringLiteral("ZZ:7A:CC:22:AC:90"), &ok);
    QVERIFY(!ok);

    QCOMPARE(proto::formatAddress(kAddress), QStringLiteral("E0:7A:CC:22:AC:90"));
    QCOMPARE(proto::formatUuid16(0x2A37), QStringLiteral("0x2A37"));
    QCOMPARE(proto::formatUuid16(0), QStringLiteral("0x0000"));

    quint16 uuid = 0;
    QVERIFY(proto::parseUuid16(QStringLiteral("2A37"), &uuid));
    QCOMPARE(uuid, quint16(0x2A37));
    QVERIFY(proto::parseUuid16(QStringLiteral("0x180d"), &uuid));
    QCOMPARE(uuid, quint16(0x180D));
    QVERIFY(proto::parseUuid16(QStringLiteral("0"), &uuid));
    QCOMPARE(uuid, quint16(0));
    QVERIFY(!proto::parseUuid16(QStringLiteral("XYZ"), &uuid));
    QVERIFY(!proto::parseUuid16(QStringLiteral("12345"), &uuid));

    QByteArray bytes;
    QVERIFY(proto::parseHexBytes(QStringLiteral("01 a0 FF"), &bytes));
    QCOMPARE(bytes, QByteArray::fromHex("01a0ff"));
    QVERIFY(proto::parseHexBytes(QString(), &bytes));
    QCOMPARE(bytes, QByteArray());
    QVERIFY(!proto::parseHexBytes(QStringLiteral("ABC"), &bytes));
    QVERIFY(!proto::parseHexBytes(QStringLiteral("GG"), &bytes));
    QCOMPARE(proto::formatHexBytes(QByteArray::fromHex("01a0ff")), QStringLiteral("01 A0 FF"));
}

void TestBleBridge::parseScanEventDecodesAdvertisement()
{
    QByteArray ad;
    ad += QByteArray::fromHex("020106");                            // flags 0x06
    ad += QByteArray::fromHex("0409"); ad += QByteArrayLiteral("PEN"); // name
    ad += QByteArray::fromHex("0503e0ff0f18");                      // 0xFFE0, 0x180F
    ad += QByteArray::fromHex("06ff5900"); ad += QByteArrayLiteral("abc"); // manufacturer

    QByteArray wire;
    wire += char(0x00);
    wire += char(0x01);
    wire += kAddress;
    wire += char(0xD6); // -42
    wire += char(0x00); // connectable
    wire += ad;

    const auto report = proto::parseScanEvent(wire);
    QVERIFY(report.has_value());
    QCOMPARE(int(report->addrType), 1);
    QCOMPARE(report->address, kAddress);
    QCOMPARE(report->rssi, -42);
    QCOMPARE(int(report->advType), 0);
    QCOMPARE(report->name, QStringLiteral("PEN"));
    QCOMPARE(report->flags, QByteArray::fromHex("06"));
    QCOMPARE(report->serviceUuids.size(), 2);
    QCOMPARE(report->serviceUuids.at(0), quint16(0xFFE0));
    QCOMPARE(report->serviceUuids.at(1), quint16(0x180F));
    QVERIFY(report->hasManufacturerData);
    QCOMPARE(report->manufacturerId, quint16(0x0059));
    QCOMPARE(report->manufacturerData, QByteArrayLiteral("abc"));
    QVERIFY(!report->truncated);
    QCOMPARE(report->advertisement, ad);

    // A TLV that runs past the end is marked, the fixed prefix still decodes.
    QByteArray truncated = wire;
    truncated += QByteArray::fromHex("0a09"); // claims 10 bytes, none follow
    const auto partial = proto::parseScanEvent(truncated);
    QVERIFY(partial.has_value());
    QVERIFY(partial->truncated);
}

void TestBleBridge::parseScanEventRejectsMalformedPayloads()
{
    QVERIFY(!proto::parseScanEvent(QByteArray()).has_value());
    QVERIFY(!proto::parseScanEvent(QByteArray::fromHex("0001e07acc22ac90")).has_value());
    // Wrong subtype byte.
    QByteArray wire;
    wire += char(0x01);
    wire += char(0x00);
    wire += kAddress;
    wire += char(0x00);
    wire += char(0x00);
    QVERIFY(!proto::parseScanEvent(wire).has_value());
}

void TestBleBridge::parseConnDiscMtuGattxDebug()
{
    // EVT.CONN: [0x00][role][addr_type][6B addr].
    QByteArray conn;
    conn += char(0x00);
    conn += char(0x01);
    conn += char(0x01);
    conn += kAddress;
    const auto connected = proto::parseConnEvent(conn);
    QVERIFY(connected.has_value());
    QCOMPARE(int(connected->role), 1);
    QCOMPARE(int(connected->addrType), 1);
    QCOMPARE(connected->address, kAddress);
    QVERIFY(!proto::parseConnEvent(conn.left(8)).has_value());

    // EVT.DISC: [0x00][role][reason].
    const auto disconnected = proto::parseDiscEvent(QByteArray::fromHex("000013"));
    QVERIFY(disconnected.has_value());
    QCOMPARE(int(disconnected->role), 0);
    QCOMPARE(int(disconnected->reason), 0x13);

    // EVT.MTU: [0x00][mtu u16 LE].
    const auto mtu = proto::parseMtuEvent(QByteArray::fromHex("00f700"));
    QVERIFY(mtu.has_value());
    QCOMPARE(*mtu, quint16(247));
    QVERIFY(!proto::parseMtuEvent(QByteArray::fromHex("00f7")).has_value());

    // EVT.GATTX notification: [0x00][uuid16 LE][data].
    const auto notify = proto::parseGattxEvent(QByteArray::fromHex("000d18010203"));
    QVERIFY(notify.has_value());
    QCOMPARE(int(notify->subtype), int(proto::kGattxNotify));
    QCOMPARE(notify->uuid16, quint16(0x180D));
    QCOMPARE(notify->data, QByteArray::fromHex("010203"));
    QVERIFY(!proto::parseGattxEvent(QByteArray::fromHex("000d")).has_value());

    // EVT.GATTX peripheral write: [0x01][uuid16 LE][handle LE][data].
    const auto write = proto::parseGattxEvent(QByteArray::fromHex("01e1ff340000ab"));
    QVERIFY(write.has_value());
    QCOMPARE(int(write->subtype), int(proto::kGattxPeripheralWrite));
    QCOMPARE(write->uuid16, quint16(0xFFE1));
    QCOMPARE(write->handle, quint16(0x0034));
    QCOMPARE(write->data, QByteArray::fromHex("00ab"));
    QVERIFY(!proto::parseGattxEvent(QByteArray::fromHex("01e1ff12")).has_value());
    QVERIFY(!proto::parseGattxEvent(QByteArray::fromHex("02")).has_value());

    // EVT.DEBUG: [tag_len][tag][msg].
    QByteArray debug;
    debug += char(3);
    debug += QByteArrayLiteral("ble");
    debug += QByteArrayLiteral("hello");
    const auto text = proto::parseDebugEvent(debug);
    QVERIFY(text.has_value());
    QCOMPARE(text->tag, QStringLiteral("ble"));
    QCOMPARE(text->message, QStringLiteral("hello"));
    QVERIFY(!proto::parseDebugEvent(QByteArray::fromHex("05") + QByteArrayLiteral("ab")).has_value());
    QVERIFY(!proto::parseDebugEvent(QByteArray()).has_value());
}

void TestBleBridge::parseResponsePayload()
{
    const proto::Response ok = proto::parseResponse(decodeSingle(frameBytes(0x83, 5, QByteArray::fromHex("00aabb"))));
    QVERIFY(ok.valid);
    QCOMPARE(int(ok.cmd), 0x83);
    QCOMPARE(int(ok.seq), 5);
    QCOMPARE(int(ok.status), 0);
    QCOMPARE(ok.body, QByteArray::fromHex("aabb"));

    const proto::Response failed =
        proto::parseResponse(decodeSingle(frameBytes(0x84, 6, QByteArray::fromHex("72"))));
    QVERIFY(failed.valid);
    QCOMPARE(int(failed.status), 0x72);
    QVERIFY(failed.body.isEmpty());

    QVERIFY(!proto::parseResponse(decodeSingle(frameBytes(0x04, 7))).valid);
    QVERIFY(!proto::parseResponse(decodeSingle(frameBytes(0x8E, 8, QByteArray::fromHex("00")))).valid);
    QVERIFY(!proto::parseResponse(decodeSingle(frameBytes(0x81, 9))).valid);
}

// ---------------------------------------------------------------------------
// domain: request correlation
// ---------------------------------------------------------------------------

void TestBleBridge::requestTrackerCorrelatesBySeq()
{
    proto::RequestTracker tracker(4);
    const auto first = tracker.allocate();
    QVERIFY(first.has_value());
    QCOMPARE(int(*first), 1);
    QVERIFY(tracker.add(*first, 0x01, 0));
    const auto second = tracker.allocate();
    QCOMPARE(int(*second), 2);
    QVERIFY(tracker.add(*second, 0x03, 0));
    QCOMPARE(tracker.pending(), 2);

    // Wrong response command does not consume the request.
    QVERIFY(!tracker.match(0x82, 1).has_value());
    QCOMPARE(tracker.pending(), 2);
    const auto matched = tracker.match(0x81, 1);
    QVERIFY(matched.has_value());
    QCOMPARE(int(matched->cmd), 0x01);
    QCOMPARE(tracker.pending(), 1);
    QVERIFY(!tracker.match(0x81, 1).has_value()); // already consumed
    QVERIFY(!tracker.match(0x81, 99).has_value()); // orphan
}

void TestBleBridge::requestTrackerExpiresAndBounds()
{
    proto::RequestTracker bounded(2);
    const auto one = bounded.allocate();
    const auto two = bounded.allocate();
    QVERIFY(one.has_value() && two.has_value());
    QVERIFY(bounded.add(*one, 0x01, 0));
    QVERIFY(bounded.add(*two, 0x01, 0));
    QVERIFY(!bounded.allocate().has_value()); // full
    QVERIFY(!bounded.add(9, 0x01, 0));        // full
    QVERIFY(!bounded.add(*one, 0x01, 0));     // duplicate
    QVERIFY(!bounded.add(0, 0x01, 0));        // SEQ 0 unused

    const QVector<proto::PendingRequest> expired = bounded.expire(100, 100);
    QCOMPARE(expired.size(), 2);
    QCOMPARE(int(expired.at(0).seq), int(*one));
    QCOMPARE(bounded.pending(), 0);

    // SEQ ring: 1..255 then wrap, never 0.
    proto::RequestTracker ring(300);
    quint8 last = 0;
    for (int index = 0; index < 255; ++index) {
        const auto seq = ring.allocate();
        QVERIFY(seq.has_value());
        QVERIFY(ring.add(*seq, 0x01, index));
        last = *seq;
    }
    QCOMPARE(int(last), 255);
    // All 255 SEQ values are in flight; free one and the ring wraps to it.
    QVERIFY(!ring.allocate().has_value());
    ring.remove(2);
    const auto wrapped = ring.allocate();
    QVERIFY(wrapped.has_value());
    QCOMPARE(int(*wrapped), 2);
}

// ---------------------------------------------------------------------------
// application: worker
// ---------------------------------------------------------------------------

void TestBleBridge::runtimeCorrelatesResponse()
{
    auto source = std::make_shared<FakeRawSource>();
    source->addSession(QStringLiteral("serial-1"), QStringLiteral("sim://ble"), egt::SourceState::Open);
    auto transport = std::make_shared<SerialSourceTransport>(source.get());
    QVERIFY(transport->attach(QStringLiteral("serial-1"), nullptr));

    BleBridgeRuntimeOptions options;
    options.requestTimeoutMs = 2000;
    options.pollIntervalMs = 5;
    options.publishIntervalMs = 5;
    BleBridgeRuntime runtime(transport, options);
    runtime.postAttach(QStringLiteral("serial-1"), QStringLiteral("sim://ble"));
    QVERIFY(waitFor([&]() { return runtime.snapshot()->link == BridgeLinkState::Attached; }));

    runtime.postRequest(static_cast<quint8>(proto::Cmd::Ping), proto::pingPayload());
    const QByteArray outbound = waitForOutbound(runtime);
    QVERIFY(!outbound.isEmpty());
    const proto::Frame request = decodeSingle(outbound);
    QCOMPARE(int(request.cmd), int(proto::Cmd::Ping));
    QVERIFY(request.seq != 0);

    source->inject(QStringLiteral("serial-1"),
                   frameBytes(static_cast<quint8>(request.cmd | 0x80), request.seq,
                              QByteArray::fromHex("00")));
    QVERIFY(waitFor([&]() {
        const auto snapshot = runtime.snapshot();
        return snapshot->hasResponse && snapshot->counters.responsesOk == 1
            && snapshot->pendingRequests == 0;
    }));
    const auto snapshot = runtime.snapshot();
    QCOMPARE(int(snapshot->lastResponseCommand), int(proto::Cmd::Ping));
    QCOMPARE(int(snapshot->lastStatus), 0);
    QVERIFY(snapshot->lastResponseText.contains(QStringLiteral("ping")));
    QCOMPARE(snapshot->counters.requestsSent, quint64(1));

    runtime.stop(3.0);
    transport->detach();
}

void TestBleBridge::runtimeTimesOutAnUnansweredRequest()
{
    auto source = std::make_shared<FakeRawSource>();
    source->addSession(QStringLiteral("serial-1"), QStringLiteral("sim://ble"), egt::SourceState::Open);
    auto transport = std::make_shared<SerialSourceTransport>(source.get());
    QVERIFY(transport->attach(QStringLiteral("serial-1"), nullptr));

    BleBridgeRuntimeOptions options;
    options.requestTimeoutMs = 120;
    options.pollIntervalMs = 5;
    options.publishIntervalMs = 5;
    BleBridgeRuntime runtime(transport, options);
    runtime.postAttach(QStringLiteral("serial-1"), QStringLiteral("sim://ble"));
    QVERIFY(waitFor([&]() { return runtime.snapshot()->link == BridgeLinkState::Attached; }));

    runtime.postRequest(static_cast<quint8>(proto::Cmd::Ping), {});
    QVERIFY(!waitForOutbound(runtime).isEmpty());
    QVERIFY(waitFor([&]() {
        const auto snapshot = runtime.snapshot();
        return snapshot->counters.requestTimeouts == 1 && snapshot->pendingRequests == 0;
    }));
    const auto snapshot = runtime.snapshot();
    QVERIFY(snapshot->error.contains(QStringLiteral("超时")));
    QCOMPARE(snapshot->counters.responsesOk, quint64(0));

    runtime.stop(3.0);
    transport->detach();
}

// ---------------------------------------------------------------------------
// infrastructure: bounded queue
// ---------------------------------------------------------------------------

void TestBleBridge::transportBoundedQueueDropsOldest()
{
    auto source = std::make_shared<FakeRawSource>();
    source->addSession(QStringLiteral("serial-1"), QStringLiteral("sim://ble"), egt::SourceState::Open);
    SerialSourceTransport transport(source.get());
    QString error;
    QVERIFY2(transport.attach(QStringLiteral("serial-1"), &error), qPrintable(error));

    // 300 chunks of 4 KiB > 256 chunks / 1 MiB: the oldest chunks must go.
    for (int index = 0; index < 300; ++index) {
        source->inject(QStringLiteral("serial-1"), QByteArray(4096, char(index & 0x7F)));
    }
    QVERIFY(transport.queuedChunks() <= 256);
    QVERIFY(transport.droppedBytes() > 0);

    QVector<QByteArray> chunks;
    transport.drain(&chunks);
    QVERIFY(!chunks.isEmpty());
    QVERIFY(chunks.size() <= 256);
    qsizetype bytes = 0;
    for (const QByteArray &chunk : chunks) {
        bytes += chunk.size();
    }
    QVERIFY(bytes <= (1 << 20));
    QCOMPARE(transport.queuedChunks(), 0);

    // A second drain finds an empty queue.
    chunks.clear();
    transport.drain(&chunks);
    QVERIFY(chunks.isEmpty());
    transport.detach();
    QCOMPARE(source->listenerCount(), 0);
}

void TestBleBridge::transportIgnoresOtherSessions()
{
    auto source = std::make_shared<FakeRawSource>();
    source->addSession(QStringLiteral("serial-1"), QStringLiteral("sim://one"), egt::SourceState::Open);
    source->addSession(QStringLiteral("serial-2"), QStringLiteral("sim://two"), egt::SourceState::Open);
    SerialSourceTransport transport(source.get());
    QVERIFY(transport.attach(QStringLiteral("serial-1"), nullptr));
    QCOMPARE(source->listenerCount(), 1);

    source->inject(QStringLiteral("serial-2"), QByteArrayLiteral("other"));
    source->inject(QStringLiteral("serial-1"), QByteArrayLiteral("mine"));
    QVector<QByteArray> chunks;
    transport.drain(&chunks);
    QCOMPARE(chunks.size(), 1);
    QCOMPARE(chunks.first(), QByteArrayLiteral("mine"));

    // The session list is the liveness signal: closing serial-1 flips it.
    QVERIFY(transport.sessionAlive());
    source->setSessionState(QStringLiteral("serial-1"), egt::SourceState::Closed);
    source->publishSessions();
    QVERIFY(!transport.sessionAlive());
    transport.detach();
}

// ---------------------------------------------------------------------------
// integration: service over the fake source
// ---------------------------------------------------------------------------

namespace {

struct ServiceFixture {
    std::shared_ptr<FakeRawSource> source = std::make_shared<FakeRawSource>();
    std::shared_ptr<SerialSourceTransport> transport;
    std::unique_ptr<BleBridgeService> service;

    ServiceFixture()
    {
        source->addSession(QStringLiteral("serial-1"), QStringLiteral("sim://ble"),
                           egt::SourceState::Open);
        transport = std::make_shared<SerialSourceTransport>(source.get());
        BleBridgeRuntimeOptions options;
        options.requestTimeoutMs = 2000;
        options.pollIntervalMs = 5;
        options.publishIntervalMs = 5;
        service = std::make_unique<BleBridgeService>(transport, options);
    }

    ~ServiceFixture()
    {
        service->shutdown(3.0);
    }

    bool attach()
    {
        QString error;
        if (!service->attachSession(QStringLiteral("serial-1"), &error)) {
            return false;
        }
        return waitFor([this]() {
            return service->snapshot()->link == BridgeLinkState::Attached;
        });
    }

    QByteArray requestFrame(int index, int timeoutMs = 4000)
    {
        QByteArray found;
        if (!waitFor(
                [this, index, &found]() {
                    const auto frames = source->sentFrames();
                    if (frames.size() <= index) {
                        return false;
                    }
                    found = frames.at(index);
                    return true;
                },
                timeoutMs)) {
            return {};
        }
        return found;
    }
};

QByteArray scanEventPayload()
{
    QByteArray ad;
    ad += QByteArray::fromHex("020106");
    ad += QByteArray::fromHex("0409");
    ad += QByteArrayLiteral("PEN");
    ad += QByteArray::fromHex("0503e0ff0f18");
    ad += QByteArray::fromHex("06ff5900");
    ad += QByteArrayLiteral("abc");

    QByteArray wire;
    wire += char(0x00);
    wire += char(0x01);
    wire += kAddress;
    wire += char(0xD6);
    wire += char(0x00);
    wire += ad;
    return wire;
}

} // namespace

void TestBleBridge::serviceScanConnectNotification()
{
    ServiceFixture fixture;
    QVERIFY(fixture.attach());

    // ---- scan_start -> response -> SCAN event ------------------------------
    QString error;
    QVERIFY2(fixture.service->scanStart(8000, &error), qPrintable(error));
    const QByteArray scanRequestWire = fixture.requestFrame(0);
    QVERIFY(!scanRequestWire.isEmpty());
    const proto::Frame scanRequest = decodeSingle(scanRequestWire);
    QCOMPARE(int(scanRequest.cmd), int(proto::Cmd::ScanStart));
    QCOMPARE(scanRequest.payload, QByteArray::fromHex("401f"));

    fixture.source->inject(
        QStringLiteral("serial-1"),
        frameBytes(static_cast<quint8>(scanRequest.cmd | 0x80), scanRequest.seq,
                   QByteArray::fromHex("00")));
    QVERIFY(waitFor([&]() { return fixture.service->snapshot()->scanning; }));

    fixture.source->inject(QStringLiteral("serial-1"),
                           frameBytes(static_cast<quint8>(proto::Evt::Scan), 1, scanEventPayload()));
    QVERIFY(waitFor([&]() { return fixture.service->snapshot()->devices.size() == 1; }));
    {
        const auto snapshot = fixture.service->snapshot();
        const ScanDevice &device = snapshot->devices.first();
        QCOMPARE(device.address, QStringLiteral("E0:7A:CC:22:AC:90"));
        QCOMPARE(device.name, QStringLiteral("PEN"));
        QCOMPARE(device.rssi, -42);
        QCOMPARE(int(device.addrType), 1);
        QCOMPARE(int(device.advType), 0);
        QCOMPARE(device.serviceUuids.size(), 2);
        QCOMPARE(device.manufacturerId, quint16(0x0059));
        QCOMPARE(device.seenCount, 1);
        QCOMPARE(snapshot->counters.scanReports, quint64(1));
    }

    // ---- connect -> response + CONN event ----------------------------------
    QVERIFY2(fixture.service->connectAddress(QStringLiteral("E0:7A:CC:22:AC:90"), false, &error),
             qPrintable(error));
    const QByteArray connectWire = fixture.requestFrame(1);
    QVERIFY(!connectWire.isEmpty());
    const proto::Frame connectRequest = decodeSingle(connectWire);
    QCOMPARE(int(connectRequest.cmd), int(proto::Cmd::Connect));
    QCOMPARE(connectRequest.payload, QByteArray::fromHex("00e07acc22ac90"));

    QByteArray connectBody;
    connectBody += char(0x00);
    connectBody += kAddress;
    fixture.source->inject(
        QStringLiteral("serial-1"),
        frameBytes(static_cast<quint8>(connectRequest.cmd | 0x80), connectRequest.seq,
                   QByteArray::fromHex("00") + connectBody));
    QByteArray connEvent;
    connEvent += char(0x00);
    connEvent += char(0x00);
    connEvent += char(0x00);
    connEvent += kAddress;
    fixture.source->inject(QStringLiteral("serial-1"),
                           frameBytes(static_cast<quint8>(proto::Evt::Conn), 2, connEvent));
    QVERIFY(waitFor([&]() {
        const auto snapshot = fixture.service->snapshot();
        return snapshot->connection.connected
            && snapshot->connection.address == QStringLiteral("E0:7A:CC:22:AC:90");
    }));
    QCOMPARE(fixture.service->snapshot()->connection.peerName, QStringLiteral("PEN"));

    // ---- notification + MTU + DEBUG ----------------------------------------
    fixture.source->inject(QStringLiteral("serial-1"),
                           frameBytes(static_cast<quint8>(proto::Evt::Gattx), 3,
                                      QByteArray::fromHex("000d18010203")));
    fixture.source->inject(QStringLiteral("serial-1"),
                           frameBytes(static_cast<quint8>(proto::Evt::Mtu), 4,
                                      QByteArray::fromHex("00f700")));
    QByteArray debug;
    debug += char(3);
    debug += QByteArrayLiteral("ble");
    debug += QByteArrayLiteral("ready");
    fixture.source->inject(QStringLiteral("serial-1"),
                           frameBytes(static_cast<quint8>(proto::Evt::Debug), 5, debug));

    QVERIFY(waitFor([&]() {
        const auto snapshot = fixture.service->snapshot();
        return snapshot->notifications.size() == 1 && snapshot->connection.mtu == 247;
    }));
    {
        const auto snapshot = fixture.service->snapshot();
        const NotificationRow &row = snapshot->notifications.first();
        QCOMPARE(int(row.subtype), int(proto::kGattxNotify));
        QCOMPARE(row.uuid16, quint16(0x180D));
        QCOMPARE(row.data, QByteArray::fromHex("010203"));
        QCOMPARE(snapshot->counters.responsesOk, quint64(2));
        QCOMPARE(snapshot->counters.notifications, quint64(1));
    }
    QVERIFY(waitFor([&]() {
        const auto current = fixture.service->snapshot();
        for (const BridgeEventRow &event : current->events) {
            if (event.kind == QStringLiteral("调试")
                && event.detail.contains(QStringLiteral("ready"))) {
                return true;
            }
        }
        return false;
    }));
    {
        const auto snapshot = fixture.service->snapshot();
        // Two responses + SCAN + CONN + GATTX + MTU + DEBUG.
        QCOMPARE(snapshot->counters.framesOk, quint64(7));
        QCOMPARE(snapshot->counters.crcErrors, quint64(0));
        QCOMPARE(snapshot->counters.resyncs, quint64(0));
        QCOMPARE(snapshot->counters.eventSeqGaps, quint64(0));
    }

    // ---- disconnect keeps the session open ---------------------------------
    fixture.service->detachSession();
    QVERIFY(waitFor([&]() {
        return fixture.service->snapshot()->link == BridgeLinkState::Detached;
    }));
    QCOMPARE(fixture.source->takeClosedSessions().size(), 0);
}

void TestBleBridge::serviceOpensSessionsOnlyOnRequest()
{
    ServiceFixture fixture;
    QCOMPARE(fixture.source->openCalls, 0);
    QCOMPARE(fixture.source->listenerCount(), 0);

    QString error;
    QVERIFY2(fixture.service->attachSession(QStringLiteral("serial-1"), &error), qPrintable(error));
    QCOMPARE(fixture.source->listenerCount(), 1);
    QVERIFY(fixture.service->snapshot()->link == BridgeLinkState::Attached
            || waitFor([&]() {
                   return fixture.service->snapshot()->link == BridgeLinkState::Attached;
               }));
    fixture.service->detachSession();
    QCOMPARE(fixture.source->listenerCount(), 0);

    // Opening a session is a user-triggered call with the fixed 921600 rate.
    fixture.source->nextSessionId = QStringLiteral("serial-owned");
    const QString opened = fixture.service->openSessionAtDefaultBaud(
        QStringLiteral("sim:///dev/fake-bridge"), &error);
    QVERIFY2(!opened.isEmpty(), qPrintable(error));
    QCOMPARE(opened, QStringLiteral("serial-owned"));
    QCOMPARE(fixture.source->openCalls, 1);
    QCOMPARE(fixture.source->openRequests.size(), 1);
    QCOMPARE(fixture.source->openRequests.first().baudRate, kDefaultBaudRate);
    QCOMPARE(fixture.source->openRequests.first().endpoint, QStringLiteral("sim:///dev/fake-bridge"));
    QVERIFY(fixture.source->openRequests.first().capture);
    QVERIFY(fixture.service->ownsSession());
    QCOMPARE(fixture.service->ownedSessionId(), QStringLiteral("serial-owned"));

    // A refusal from the source becomes a user-visible error.
    fixture.source->failOpen = true;
    const QString refused = fixture.service->openSessionAtDefaultBaud(
        QStringLiteral("sim:///dev/busy"), &error);
    QVERIFY(refused.isEmpty());
    QVERIFY(error.contains(QStringLiteral("占用")));
    QVERIFY(fixture.service->ownsSession());

    fixture.service->closeOwnedSession();
    QVERIFY(!fixture.service->ownsSession());
    const QList<QString> closed = fixture.source->takeClosedSessions();
    QCOMPARE(closed.size(), 1);
    QCOMPARE(closed.first(), QStringLiteral("serial-owned"));
    QCOMPARE(fixture.source->listenerCount(), 0);
}

void TestBleBridge::serviceReportsSessionLoss()
{
    ServiceFixture fixture;
    QVERIFY(fixture.attach());
    fixture.source->setSessionState(QStringLiteral("serial-1"), egt::SourceState::Closed);
    fixture.source->publishSessions();
    QVERIFY(waitFor([&]() {
        return fixture.service->snapshot()->link == BridgeLinkState::Failed;
    }));
    const auto snapshot = fixture.service->snapshot();
    QVERIFY(snapshot->error.contains(QStringLiteral("会话已关闭")));
    QString error;
    QVERIFY(!fixture.service->ping(&error));
    QVERIFY(!error.isEmpty());
}

// ---------------------------------------------------------------------------
// presentation / module
// ---------------------------------------------------------------------------

void TestBleBridge::bridgeCoalescesSnapshots()
{
    BleBridgeBridge bridge(nullptr, 4, 10);
    QVector<quint64> revisions;
    bridge.setSnapshotHandler(
        [&revisions](const BleBridgeSnapshotPtr &snapshot) { revisions.append(snapshot->revision); });
    int drops = 0;
    bridge.setOverflowHandler([&drops](int dropped) { drops += dropped; });
    // Queue ten complete states before the timer runs: only the newest matters.
    for (quint64 revision = 1; revision <= 10; ++revision) {
        auto snapshot = std::make_shared<BleBridgeSnapshot>();
        snapshot->revision = revision;
        bridge.onSnapshot(snapshot);
    }
    QVERIFY(bridge.pending() <= 4);
    QVERIFY(bridge.dropped() > 0);
    bridge.start();
    QVERIFY(waitFor([&]() { return !revisions.isEmpty() && revisions.last() == 10; }, 2000));
    QCOMPARE(revisions.last(), quint64(10));
    QVERIFY(drops > 0);
    bridge.stop();
}

void TestBleBridge::moduleActivateCreatesPaneWithoutHardware()
{
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    auto source = std::make_shared<FakeRawSource>();
    source->addSession(QStringLiteral("serial-1"), QStringLiteral("sim://ble"),
                       egt::SourceState::Open);
    FakeHost host;
    host.workspacePath = workspace.path();
    host.registry.add<egt::IRawSource>(std::static_pointer_cast<egt::IRawSource>(source));
    host.registry.add<Settings>(
        std::make_shared<Settings>(workspace.filePath(QStringLiteral("settings.ini"))));

    auto module = createBleBridgeModule();
    QCOMPARE(module->id(), QStringLiteral("blebridge"));
    QCOMPARE(module->title(), QStringLiteral("BLE 桥"));

    module->activate(host);
    QVERIFY(host.errors.isEmpty());
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.first().id, QStringLiteral("blebridge.main"));
    QCOMPARE(host.panes.first().title, QStringLiteral("BLE 桥"));
    // activate must not open or subscribe to anything.
    QCOMPARE(source->openCalls, 0);
    QCOMPARE(source->listenerCount(), 0);

    QWidget *pane = host.panes.first().create(nullptr);
    QVERIFY(pane != nullptr);
    auto *bridgePane = dynamic_cast<BleBridgePane *>(pane);
    QVERIFY(bridgePane != nullptr);
    QCOMPARE(bridgePane->sessionCombo()->count(), 1);
    QCOMPARE(bridgePane->sessionCombo()->itemData(0).toString(), QStringLiteral("serial-1"));
    QVERIFY(bridgePane->attachButton() != nullptr);
    QVERIFY(bridgePane->deviceTable()->rowCount() == 0);
    QCOMPARE(source->openCalls, 0);
    QCOMPARE(source->listenerCount(), 0);

    module->deactivate();
    module->deactivate(); // idempotent
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(source->openCalls, 0);
    QCOMPARE(source->listenerCount(), 0);
}

QTEST_MAIN(TestBleBridge)
#include "tst_blebridge.moc"
